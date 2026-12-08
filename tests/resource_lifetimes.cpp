#include "engine/graphics/diagnostics/gpu_timestamps.h"
#include "engine/graphics/memory/static_upload.h"
#include "engine/graphics/resources/resource.h"
#include "render_fixture.h"

#include <chrono>
#include <exception>
#include <future>
#include <iostream>
#include <limits>
#include <memory>
#include <stdexcept>
#include <string_view>
#include <thread>
#include <utility>

namespace {
using namespace tajs;

void require(bool condition, const char* message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

template <class Work> void run_with_gpu_held(graphics::Device& device, Work work) {
    Microsoft::WRL::ComPtr<ID3D12Fence> gate;
    graphics::check(device.native().CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&gate)), "Create resource lifetime test gate");
    device.enqueue_wait(*gate.Get(), 1);
    std::promise<void> queued;
    auto               completion = queued.get_future();
    std::jthread       submitter([&] {
        try {
            work();
            queued.set_value();
        } catch (...) {
            queued.set_exception(std::current_exception());
        }
    });
    const auto         status = completion.wait_for(std::chrono::seconds(5));
    graphics::check(gate->Signal(1), "Release resource lifetime test gate");
    submitter.join();
    completion.get();
    require(status == std::future_status::ready, "Scene publication drained a queue with free submission slots.");
}

void run(const std::filesystem::path& assets_dir, bool warp, graphics::ValidationMode validation) {
    auto document = test::open_source_world(test::lab_directory / "Sources" / "Textured.gltf");
    require(document.sections.size() == 2 && document.sections[0].mesh, "Resource fixture must have shared textured geometry.");
    auto alternate = document.sections[0].material.metallic_roughness_texture.image;
    require(alternate && alternate != document.sections[0].material.base_color_texture.image,
            "Resource fixture must contain a second image for typed view replacement.");
    document.camera = {};
    document.camera.position = {0, 0, -6};
    graphics::Device device(warp, validation);
    bool             overflow_rejected = false;
    try {
        graphics::GpuTimestamps timestamps(device, std::numeric_limits<unsigned>::max());
    } catch (const std::invalid_argument&) {
        overflow_rejected = true;
    }
    require(overflow_rejected, "The timestamp interval count must leave room for the final timestamp.");

    auto const         resources = std::make_shared<renderer::RenderResources>(device);
    renderer::Renderer viewer(device, assets_dir, resources);
    viewer.resize(128, 96);
    renderer::FrameOptions frame;
    frame.output = renderer::Output::BaseColor;
    test::publish(viewer, document, false);
    viewer.draw(document.camera, frame);
    const auto original = viewer.capture();

    D3D12_FEATURE_DATA_FORMAT_SUPPORT planar_support{
        .Format = DXGI_FORMAT_NV12, .Support1 = D3D12_FORMAT_SUPPORT1_NONE, .Support2 = D3D12_FORMAT_SUPPORT2_NONE};
    if (SUCCEEDED(
            device.check_feature_support(D3D12_FEATURE_FORMAT_SUPPORT, &planar_support, graphics::d3d_uint<sizeof(planar_support)>())) &&
        (planar_support.Support1 & D3D12_FORMAT_SUPPORT1_TEXTURE2D) != D3D12_FORMAT_SUPPORT1_NONE) {
        const auto planar = graphics::create_texture_2d(device.native(), 8, 8, DXGI_FORMAT_NV12, D3D12_RESOURCE_FLAG_NONE,
                                                        D3D12_RESOURCE_STATE_COPY_SOURCE, nullptr, L"Multi-plane readback test");
        const auto submission = device.last_submission();
        bool       rejected = false;
        try {
            device.read_texture_2d(*planar.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE);
        } catch (const std::invalid_argument&) {
            rejected = true;
        }
        require(rejected && device.last_submission() == submission, "Multi-plane readback must fail before a partial GPU copy.");
    }

    const auto reject_bad_binding = [&](const auto& edit) {
        auto  malformed = document;
        auto& section = malformed.sections.front();
        section.mesh = std::make_shared<assets::MeshAsset>(*section.mesh);
        edit(section.material.base_color_texture);
        const auto submission = device.last_submission();
        const auto staged = device.upload_staging_stats().staged_bytes;
        bool       rejected = false;
        try {
            test::publish(viewer, std::move(malformed), false);
        } catch (const std::invalid_argument&) {
            rejected = true;
        }
        require(rejected, "A malformed material texture sampler must be rejected.");
        require(device.last_submission() == submission && device.upload_staging_stats().staged_bytes == staged,
                "Malformed material texture samplers must be rejected before uploading new meshes.");
    };
    reject_bad_binding([](auto& binding) { binding.texcoord = 2U; });
    reject_bad_binding([](auto& binding) { binding.address_v = static_cast<assets::TextureAddress>(-1); });
    viewer.draw(document.camera, frame);
    require(viewer.capture() == original, "Rejected sampler edits must preserve the published material.");

    auto recolored_document = document;
    for (auto& object : recolored_document.sections) {
        object.material.base_color_texture.image = alternate;
    }
    run_with_gpu_held(device, [&] {
        viewer.draw(document.camera, frame, renderer::FrameExecution::Queued);
        const auto upload = test::publish(viewer, recolored_document, false);
        require(upload.texture_uploads == 1, "A replacement SRGB view should stage once across both instances.");
        require(device.upload_staging_stats().deferred_resources > 0, "The old texture must survive the queued draw.");
    });
    require(viewer.capture() == original, "Changing a typed binding must leave submitted shader descriptors intact.");
    viewer.draw(document.camera, frame);
    const auto recolored = viewer.capture();
    require(recolored != original, "The next draw must sample the replacement texture.");

    auto empty = recolored_document;
    empty.sections.clear();
    run_with_gpu_held(device, [&] {
        viewer.draw(document.camera, frame, renderer::FrameExecution::Queued);
        test::publish(viewer, empty, false);
        require(device.upload_staging_stats().deferred_resources >= 2, "Submitted geometry buffers must survive removal.");
    });
    require(viewer.capture() == recolored, "Submitted indirect draws must retain removed geometry and material textures.");
    viewer.draw(empty.camera, frame);
    require(viewer.capture() != recolored, "The next draw must drop removed geometry.");

    std::vector<std::byte>             small_bytes(256, std::byte{0x5c});
    const graphics::StaticBufferUpload upload{small_bytes, D3D12_RESOURCE_STATE_COPY_SOURCE, L"Upload reuse test"};
    for (unsigned i = 0; i < graphics::CommandQueue::slot_count * 2; ++i) {
        graphics::upload_static_buffers(device, std::span(&upload, 1));
    }
    const auto reused = device.upload_staging_stats();
    require(reused.reuses >= graphics::CommandQueue::slot_count, "Repeated uploads should reuse slot-owned staging.");
    require(reused.reusable_capacity_bytes <= 16 * 1024 * 1024 * graphics::CommandQueue::slot_count,
            "Reusable staging capacity must remain bounded.");

    std::vector<std::byte>             large_bytes(17 * 1024 * 1024);
    const graphics::StaticBufferUpload large_upload{large_bytes, D3D12_RESOURCE_STATE_COPY_SOURCE, L"Transient upload test"};
    graphics::upload_static_buffers(device, std::span(&large_upload, 1));
    device.wait_idle();
    const auto completed = device.upload_staging_stats();
    require(completed.transient_allocations == reused.transient_allocations + 1 &&
                completed.reusable_capacity_bytes == reused.reusable_capacity_bytes,
            "Oversized uploads must retire transient staging without increasing persistent capacity.");
    require(completed.deferred_resources == 0, "Completed scene resources must be reaped after the fence.");

    const auto level = scene::open_level(test::lab_level("Cornell.tlevel"));
    const auto cornell = scene::extract_render_world(level.document, level.assets);
    frame = renderer::frame_options(level.render_settings);
    frame.output = renderer::Output::PathReference;
    test::publish(viewer, cornell, true);
    viewer.resize(96, 64);
    require(!viewer.preview_texture().resource, "A new preview target must remain unpublished until recorded.");
    device.wait_idle();
    auto          copied = graphics::create_texture_2d(device.native(), 48, 40, renderer::PreviewTexture::format, D3D12_RESOURCE_FLAG_NONE,
                                                       D3D12_RESOURCE_STATE_COPY_DEST, nullptr, L"Preview subregion test");
    std::uint64_t scene_submission = 0;
    run_with_gpu_held(device, [&] {
        require(device.try_begin_frame(), "A free submission slot must open while the GPU is busy.");
        viewer.record(cornell.camera, frame);
        const auto preview = viewer.preview_texture();
        require(preview.resource && preview.width == 96 && preview.height == 64,
                "The application must be able to use the recorded preview immediately in this list.");
        device.submit(false);
        scene_submission = device.last_submission();
        require(!device.submission_complete(scene_submission), "An application must see that GPU scene work is still in flight.");
        const auto samples = viewer.path_samples();
        require(samples == 1, "The scene recording must advance reference accumulation once.");

        auto* list = device.try_begin_frame();
        require(list, "A following composition-only submission must have its own free slot.");
        const renderer::OverlayTriangle triangle{{DirectX::XMFLOAT2{-1, 1}, {0, 1}, {-1, 0}}, 0xff0000ff};
        viewer.record_preview_overlay(nullptr, std::span(&triangle, 1));
        const D3D12_TEXTURE_COPY_LOCATION source{
            .pResource = preview.resource, .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, .SubresourceIndex = 0};
        const D3D12_TEXTURE_COPY_LOCATION destination{
            .pResource = copied.Get(), .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, .SubresourceIndex = 0};
        const D3D12_BOX region{0, 0, 0, 48, 40, 1};
        list->CopyTextureRegion(&destination, 0, 0, 0, &source, &region);
        device.submit(false);
        require(viewer.path_samples() == samples && viewer.preview_texture().resource == preview.resource,
                "Composition must preserve scene accumulation and the current preview resource.");

        require(device.try_begin_frame(), "The last free slot must remain available.");
        device.submit(false);
        require(!device.try_begin_frame(), "A saturated command ring must report backpressure without waiting.");
        viewer.resize(80, 60);
        require(!viewer.preview_texture().resource, "Resize must invalidate the published preview view.");
        require(device.upload_staging_stats().deferred_resources >= 13,
                "Resize must retire the old frame products and path history after in-flight composition.");
    });
    const auto cropped = device.read_rgba(*copied.Get(), D3D12_RESOURCE_STATE_COPY_DEST);
    const auto triangle_pixel = (4 * 48 + 4) * 4;
    require(cropped.size() == 48 * 40 * 4 && cropped[triangle_pixel] == 255 && cropped[triangle_pixel + 1] == 0 &&
                cropped[triangle_pixel + 2] == 0 && cropped[triangle_pixel + 3] == 255,
            "A composition-only list must be able to consume the previous preview across resize.");
    require(device.submission_complete(scene_submission), "Readback must observe completion of previously queued scene work.");
    viewer.draw(cornell.camera, frame);
    const auto resized = viewer.preview_texture();
    require(resized.resource && resized.width == 80 && resized.height == 60 && viewer.path_samples() == 1,
            "The resized target must be independently republished with fresh accumulation.");

    for (const auto output : {renderer::Output::Depth, renderer::Output::Lighting}) {
        frame.output = output;
        frame.temporal_antialiasing = true;
        viewer.draw(cornell.camera, frame);
        const auto expected_preview = viewer.capture();
        device.begin();
        viewer.record_preview_overlay(nullptr);
        device.submit(false);
        require(viewer.capture() == expected_preview, "Redrawing preview overlays must reuse the same depth or resolved temporal surface.");
    }

    const auto                   textured = scene::open_level(test::lab_level("NativeTextured.tlevel"));
    const auto                   textured_world = scene::extract_render_world(textured.document, textured.assets);
    const renderer::FrameOptions preview_frame{.ambient_occlusion = false, .gpu_frustum_culling = false};
    viewer.resize(96, 64);
    const auto resident = viewer.set_world(textured_world, false);
    require(resident.mesh_uploads > 0 && resident.texture_uploads > 0, "The preview fixture requires a resident mesh and texture.");
    viewer.draw(textured_world.camera, preview_frame);
    const auto expected_asset_preview = viewer.capture();

    renderer::Renderer asset_view(device, assets_dir, resources);
    asset_view.resize(96, 64);
    const auto shared = asset_view.set_world(textured_world, false);
    require(shared.meshes_in_use == resident.meshes_in_use && shared.mesh_uploads == 0 && shared.texture_uploads == 0,
            "An independent view must reuse matching immutable mesh and texture resources on the same device.");
    static_cast<void>(device.begin());
    viewer.record(textured_world.camera, preview_frame);
    asset_view.record(textured_world.camera, preview_frame);
    device.submit();
    require(asset_view.capture() == expected_asset_preview,
            "Both views must bind their own descriptors when recording to the same direct command list.");
    static_cast<void>(viewer.set_world({}, false));
    asset_view.draw(textured_world.camera, preview_frame);
    require(asset_view.capture() == expected_asset_preview,
            "Closing the source world must preserve pixels and resource lifetimes in the preview view.");

    auto expanded = textured_world;
    auto distinct = expanded.sections.front();
    distinct.mesh = std::make_shared<assets::MeshAsset const>(*distinct.mesh);
    distinct.id = std::numeric_limits<scene::EntityId>::max();
    static_cast<void>(expanded.sections.insert(expanded.sections.begin(), std::move(distinct)));
    for (auto& section : expanded.sections) {
        section.material.base_color = {0.0F, 0.0F, 0.0F};
    }

    const auto ray_resources = std::make_shared<renderer::RenderResources>(device);
    auto       expanded_view = std::make_unique<renderer::Renderer>(device, assets_dir, ray_resources);
    require(expanded_view->set_world(std::move(expanded), true).ray_blas_uploaded, "The first view must publish a packed GPU ray atlas.");

    renderer::Renderer subset_view(device, assets_dir, ray_resources);
    subset_view.resize(96, 64);
    const auto subset = subset_view.set_world(textured_world, true);
    require(!subset.ray_blas_uploaded && subset.ray_tlas_rebuilt,
            "A view over a subset of the atlas must reuse GPU BLAS backing and build its own TLAS.");
    expanded_view.reset();

    renderer::Renderer standalone(device, assets_dir);
    standalone.resize(96, 64);
    require(standalone.set_world(textured_world, true).ray_blas_uploaded, "An isolated device cache must publish its own atlas.");
    const renderer::FrameOptions reference{.output = renderer::Output::PathReference, .reference_samples = 1U};
    standalone.draw(textured_world.camera, reference);
    subset_view.draw(textured_world.camera, reference);
    require(standalone.path_samples() == 1U && subset_view.path_samples() == 1U, "Both views must render an actual path reference sample.");
    require(
        subset_view.capture() == standalone.capture(),
        "Shared atlas offsets and independent ray materials must preserve the subset's path reference output after closing another view.");
}
} // namespace

int wmain(int argc, wchar_t** argv) {
    try {
        if (argc < 2) {
            throw std::invalid_argument("Provide the staged asset directory.");
        }
        bool warp = true;
        bool validate = false;
        bool debug_layer = false;
        for (int i = 2; i < argc; ++i) {
            const std::wstring_view option = argv[i];
            if (option == L"--hardware") {
                warp = false;
            } else if (option == L"--validate") {
                validate = true;
            } else if (option == L"--debug-layer") {
                debug_layer = true;
            }
        }
        auto const validation = validate      ? graphics::ValidationMode::Gpu
                                : debug_layer ? graphics::ValidationMode::Api
                                              : graphics::ValidationMode::Default;
        run(argv[1], warp, validation);
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
