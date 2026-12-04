#include "engine/graphics/memory/static_upload.h"
#include "engine/renderer/frame/renderer.h"

#include <chrono>
#include <exception>
#include <future>
#include <iostream>
#include <stdexcept>
#include <string_view>
#include <thread>

namespace {
using namespace tajs;

void require(bool condition, const char *message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

template<class Work>
void run_with_gpu_held(graphics::Device &device, Work work) {
    Microsoft::WRL::ComPtr<ID3D12Fence> gate;
    graphics::check(device.native().CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&gate)), "Create resource lifetime test gate");
    device.enqueue_wait(*gate.Get(), 1);
    std::promise<void> queued;
    auto completion = queued.get_future();
    std::jthread submitter([&] {
        try {
            work();
            queued.set_value();
        } catch (...) {
            queued.set_exception(std::current_exception());
        }
    });
    const auto status = completion.wait_for(std::chrono::seconds(5));
    graphics::check(gate->Signal(1), "Release resource lifetime test gate");
    submitter.join();
    completion.get();
    require(status == std::future_status::ready, "Scene publication drained a queue with free submission slots.");
}

void run(const std::filesystem::path &assets_dir, bool warp, bool validate) {
    auto document = scene::read_scene(assets_dir / "textured.gltf");
    require(document.objects.size() == 2 && document.objects[0].mesh, "Resource fixture must have shared textured geometry.");
    auto alternate = document.objects[0].material.metallic_roughness_texture.image;
    require(alternate && alternate != document.objects[0].material.base_color_texture.image,
            "Resource fixture must contain a second image for typed view replacement.");
    document.camera = {};
    document.camera.position = {0, 0, -6};
    graphics::Device device(nullptr, warp, validate);
    renderer::Renderer viewer(device, assets_dir);
    viewer.resize(128, 96);
    auto frame = renderer::frame_options(document.render_settings);
    frame.output = renderer::Output::BaseColor;
    viewer.set_scene(document, false);
    viewer.draw(document.camera, frame);
    const auto original = viewer.capture();

    auto recolored_document = document;
    for (auto &object : recolored_document.objects) {
        object.material.base_color_texture.image = alternate;
    }
    run_with_gpu_held(device, [&] {
        viewer.draw(document.camera, frame, renderer::FrameDestination::Window);
        const auto upload = viewer.set_scene(recolored_document, false);
        require(upload.texture_uploads == 1, "A replacement SRGB view should stage once across both instances.");
        require(device.upload_staging_stats().deferred_resources > 0, "The old texture must survive the queued draw.");
    });
    require(viewer.capture() == original, "Changing a typed binding must leave submitted shader descriptors intact.");
    viewer.draw(document.camera, frame);
    const auto recolored = viewer.capture();
    require(recolored != original, "The next draw must sample the replacement texture.");

    auto empty = recolored_document;
    empty.objects.clear();
    run_with_gpu_held(device, [&] {
        viewer.draw(document.camera, frame, renderer::FrameDestination::Window);
        viewer.set_scene(empty, false);
        require(device.upload_staging_stats().deferred_resources >= 2, "Submitted geometry buffers must survive removal.");
    });
    require(viewer.capture() == recolored, "Submitted indirect draws must retain removed geometry and material textures.");
    viewer.draw(empty.camera, frame);
    require(viewer.capture() != recolored, "The next draw must drop removed geometry.");

    std::vector<std::byte> small_bytes(256, std::byte{0x5c});
    const graphics::StaticBufferUpload upload{small_bytes, D3D12_RESOURCE_STATE_COPY_SOURCE, L"Upload reuse test"};
    for (unsigned i = 0; i < graphics::CommandQueue::slot_count * 2; ++i) {
        graphics::upload_static_buffers(device, std::span(&upload, 1));
    }
    const auto reused = device.upload_staging_stats();
    require(reused.reuses >= graphics::CommandQueue::slot_count, "Repeated uploads should reuse slot-owned staging.");
    require(reused.reusable_capacity_bytes <= 16 * 1024 * 1024 * graphics::CommandQueue::slot_count,
            "Reusable staging capacity must remain bounded.");

    std::vector<std::byte> large_bytes(17 * 1024 * 1024);
    const graphics::StaticBufferUpload large_upload{large_bytes, D3D12_RESOURCE_STATE_COPY_SOURCE, L"Transient upload test"};
    graphics::upload_static_buffers(device, std::span(&large_upload, 1));
    device.wait_idle();
    const auto completed = device.upload_staging_stats();
    require(completed.transient_allocations == reused.transient_allocations + 1 &&
                completed.reusable_capacity_bytes == reused.reusable_capacity_bytes,
            "Oversized uploads must retire transient staging without increasing persistent capacity.");
    require(completed.deferred_resources == 0, "Completed scene resources must be reaped after the fence.");
}
} // namespace

int wmain(int argc, wchar_t **argv) {
    try {
        if (argc < 2) {
            throw std::invalid_argument("Provide the staged asset directory.");
        }
        bool warp = true;
        bool validate = false;
        for (int i = 2; i < argc; ++i) {
            const std::wstring_view option = argv[i];
            if (option == L"--hardware") {
                warp = false;
            } else if (option == L"--validate") {
                validate = true;
            }
        }
        run(argv[1], warp, validate);
        return 0;
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
