#include "tests/support/graphics.h"
#include "tests/support/gpu_gate.h"
#include "engine/graphics/diagnostics/capability_report.h"
#include "engine/graphics/diagnostics/options.h"
#include "engine/graphics/diagnostics/resource_events.h"
#include "engine/graphics/diagnostics/gpu_timestamps.h"
#include "engine/graphics/memory/static_upload.h"
#include "engine/graphics/memory/texture_upload.h"
#include "engine/graphics/memory/admission.h"
#include "engine/graphics/resources/resource.h"
#include "engine/renderer/frame/frame_layout.h"
#include "engine/renderer/frame/frame_targets.h"
#include "tests/support/render_fixture.h"

#include <algorithm>
#include <array>
#include <iostream>
#include <limits>
#include <memory>
#include <stdexcept>
#include <string_view>
#include <utility>

namespace {
using namespace tajs;

using tajs::test::require;
using tajs::test::run_with_gpu_held;

void run(const std::filesystem::path& assets_dir, graphics::ValidationMode validation) {
    auto document = test::open_source_world(test::lab_directory / "Sources" / "Textured.gltf");
    require(document.sections.size() == 2 && document.sections[0].mesh, "Resource fixture must have shared textured geometry.");
    auto alternate = document.sections[0].material.metallic_roughness_texture.image;
    require(alternate && alternate != document.sections[0].material.base_color_texture.image,
            "Resource fixture must contain a second image for typed view replacement.");
    document.camera = {};
    document.camera.position = {0, 0, -6};
    graphics::Device device(validation);
    bool             overflow_rejected = false;
    try {
        graphics::GpuTimestamps timestamps(device, std::numeric_limits<unsigned>::max());
    } catch (const std::invalid_argument&) {
        overflow_rejected = true;
    }
    require(overflow_rejected, "The timestamp interval count must leave room for the final timestamp.");

    auto const         resources = std::make_shared<renderer::RenderResources>(device);
    renderer::Renderer viewer(device, assets_dir, resources);
    using graphics::MemorySubsystem;
    auto const fixed = device.gpu_memory_snapshot();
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
    // Publication invalidates captures of the current scene. The submitted
    // preview must still be readable by the compositor until the next draw.
    auto submitted_preview = [&] {
        EXPECT_THROW(static_cast<void>(viewer.capture()), std::logic_error);
        auto const preview = viewer.preview_texture();
        require(preview.resource != nullptr, "The submitted preview must remain available.");
        return device.read_rgba(*preview.resource, renderer::PreviewTexture::state);
    };
    require(submitted_preview() == original, "Changing a typed binding must leave submitted shader descriptors intact.");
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
    require(submitted_preview() == recolored, "Submitted indirect draws must retain removed geometry and material textures.");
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

    auto             joined = upload;
    std::array const extra{upload.bytes.first(128)};
    joined.additional = extra;
    std::array const fresh{upload, upload, joined, upload};
    auto const       parts = graphics::upload_fresh_buffers(device, fresh, 512);
    ASSERT_EQ(parts.size(), 4U);
    for (unsigned i = 0; i < parts.size(); ++i)
        EXPECT_EQ(parts[i]->GetDesc().Width, i == 2 ? 384U : 256U);
    EXPECT_EQ(device.upload_staging_stats().reuses, reused.reuses + 3);
    joined.predecessor = parts[0].Get();
    EXPECT_THROW(graphics::upload_fresh_buffers(device, std::span(&joined, 1), 512), std::invalid_argument);

    std::vector<std::byte>             large_bytes(17 * 1024 * 1024);
    const graphics::StaticBufferUpload large_upload{large_bytes, D3D12_RESOURCE_STATE_COPY_SOURCE, L"Transient upload test"};
    graphics::upload_static_buffers(device, std::span(&large_upload, 1));
    device.wait_idle();
    const auto completed = device.upload_staging_stats();
    require(completed.transient_allocations == reused.transient_allocations + 1 &&
                completed.reusable_capacity_bytes == reused.reusable_capacity_bytes,
            "Oversized uploads must retire transient staging without increasing persistent capacity.");
    require(completed.deferred_resources == 0, "Completed scene resources must be reaped after the fence.");

    const auto level = scene::open_scene(test::lab_level("Cornell.tscene"));
    const auto cornell = scene::extract_render_world(level.document, level.assets);
    frame = renderer::frame_options(level.render_settings);
    renderer::select_frame_output(frame, renderer::Output::PathReference);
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
        auto const live = device.gpu_memory_snapshot();
        viewer.resize(80, 60);
        require(!viewer.preview_texture().resource, "Resize must invalidate the published preview view.");
        // Track the actual products of this view, including both progressive
        // history slots. Reference does not allocate unused raster attachments.
        auto const queued = device.gpu_memory_snapshot();
        for (auto owner : {MemorySubsystem::FrameTargets, MemorySubsystem::Reconstruction}) {
            auto const& base = fixed.subsystem(owner);
            auto const& active = live.subsystem(owner);
            auto const& retiring = queued.subsystem(owner);
            EXPECT_GT(active.allocated_bytes, base.allocated_bytes);
            EXPECT_EQ(active.pending_retirement_bytes, 0U);
            EXPECT_EQ(retiring.pending_retirement_bytes, active.allocated_bytes - base.allocated_bytes);
            EXPECT_GE(retiring.live_allocations, active.live_allocations);
        }
    });
    const auto cropped = device.read_rgba(*copied.Get(), D3D12_RESOURCE_STATE_COPY_DEST);
    const auto triangle_pixel = (4 * 48 + 4) * 4;
    require(cropped.size() == 48 * 40 * 4 && cropped[triangle_pixel] == 255 && cropped[triangle_pixel + 1] == 0 &&
                cropped[triangle_pixel + 2] == 0 && cropped[triangle_pixel + 3] == 255,
            "A composition-only list must be able to consume the previous preview across resize.");
    require(device.submission_complete(scene_submission), "Readback must observe completion of previously queued scene work.");
    // Preparing the next submission collects resources whose fences have completed.
    viewer.draw(cornell.camera, frame);
    auto const retired = device.gpu_memory_snapshot();
    EXPECT_EQ(retired.subsystem(MemorySubsystem::FrameTargets).pending_retirement_bytes, 0U);
    EXPECT_EQ(retired.subsystem(MemorySubsystem::Reconstruction).pending_retirement_bytes, 0U);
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

    const auto                   textured = scene::open_scene(test::lab_level("NativeTextured.tscene"));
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

TEST(GraphicsCapabilities, DistinguishesUnavailableQueriesFromZero) {
    auto const report = tajs::graphics::capability_report([](D3D12_FEATURE feature, void* data, UINT size) -> HRESULT {
        if (feature == D3D12_FEATURE_D3D12_OPTIONS21) {
            EXPECT_EQ(size, sizeof(D3D12_FEATURE_DATA_D3D12_OPTIONS21));
            static_cast<D3D12_FEATURE_DATA_D3D12_OPTIONS21*>(data)->ExecuteIndirectTier = D3D12_EXECUTE_INDIRECT_TIER_1_1;
            return S_OK;
        }
        return E_INVALIDARG;
    });
    EXPECT_NE(report.find("[D3D12_OPTIONS22]\n  unavailable (HRESULT 0x80070057)"), std::string::npos);
    EXPECT_EQ(report.find("Max1DDispatchSize ="), std::string::npos);
    EXPECT_NE(report.find("WorkGraphsTier = 0"), std::string::npos);
    EXPECT_NE(report.find("ExecuteIndirectTier = 11"), std::string::npos);
}

TEST(GraphicsResourceLifetimesGpu, FeatureReport) {
    tajs::graphics::Device device(tajs::test::validation());
    auto const             report = tajs::graphics::capability_report(
        [&](D3D12_FEATURE feature, void* data, UINT size) { return device.check_feature_support(feature, data, size); });
    EXPECT_NE(report.find("EnhancedBarriersSupported = 1"), std::string::npos);
    EXPECT_NE(report.find("[D3D12_OPTIONS_PREVIEW]"), std::string::npos);
    EXPECT_NE(report.find("[FENCE_BARRIERS COPY]"), std::string::npos);
    EXPECT_NE(report.find("[BARRIER_LAYOUT COMPUTE COPY_DEST]"), std::string::npos);
    EXPECT_NE(report.find("[FORMAT_INFO R32_UINT]\n  PlaneCount = 1"), std::string::npos);
    EXPECT_NE(report.find("[MULTISAMPLE_QUALITY_LEVELS D32_FLOAT 4x]"), std::string::npos);
}

TEST(GraphicsResourceLifetimesGpu, Contracts) {
    auto validation = tajs::test::validation();
    run(tajs::test::shader_assets(), validation);
}

TEST(GraphicsMemoryAdmission, OverlapScratchAndUnavailableBudget) {
    using namespace tajs::graphics;
    constexpr auto    unlimited = std::numeric_limits<std::uint64_t>::max();
    VideoMemoryBudget sample{.budget_bytes = 1000, .usage_bytes = 850, .available_for_reservation_bytes = 0, .reserved_bytes = 0};
    // The sample already includes 200 bytes of retiring backing. Never subtract
    // them from usage or charge them again while the old and new copies overlap.
    EXPECT_EQ(plan_admission(sample, unlimited, {100, 50}).result, AdmissionResult::Preferred);
    EXPECT_EQ(plan_admission(sample, unlimited, {100, 51}).result, AdmissionResult::Deferred);
    auto const reduced = plan_admission(sample, unlimited, {500, 1}, MemoryDemand{100, 30});
    EXPECT_EQ(reduced.result, AdmissionResult::Reduced);
    EXPECT_EQ(reduced.growth, 130U);
    EXPECT_EQ(plan_admission(sample, unlimited, {1000, 1}).result, AdmissionResult::Impossible);
    EXPECT_EQ(plan_admission(sample, 99, {100}).result, AdmissionResult::Impossible);
    sample.usage_bytes = 1100;
    EXPECT_EQ(plan_admission(sample, unlimited, {1}).result, AdmissionResult::Deferred);
    sample.usage_bytes = 650;
    EXPECT_EQ(plan_admission(sample, unlimited, {100, 51}).result, AdmissionResult::Preferred);
    EXPECT_EQ(plan_admission({}, unlimited, {80}).result, AdmissionResult::Unmeasured);
    EXPECT_EQ(plan_admission({}, unlimited, {unlimited - 1, 2}).result, AdmissionResult::Impossible);
    EXPECT_EQ(plan_admission({}, 0, {1}).result, AdmissionResult::Impossible);
    EXPECT_EQ(plan_admission({}, unlimited, {0}).growth, 0U);
}

TEST(GraphicsResourceLifetimesGpu, CanceledRetirementWaitsForPriorSubmission) {
    using namespace tajs::graphics;
    Device     device(tajs::test::validation());
    auto const before = device.gpu_memory_snapshot().subsystem(MemorySubsystem::Visibility);
    auto       resource = create_buffer(device.native(), 4096, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COMMON, L"Canceled retirement",
                                        MemorySubsystem::Visibility);
    auto const allocated = device.gpu_memory_snapshot().subsystem(MemorySubsystem::Visibility).allocated_bytes;
    run_with_gpu_held(device, [&] {
        device.begin();
        device.submit(false);
        device.begin();
        device.defer_release(std::array{resource.Get()});
        resource.Reset();
        device.cancel_recording();
        // Reusing the canceled slot must not free a prior frame's backing.
        device.begin();
        auto const queued = device.gpu_memory_snapshot().subsystem(MemorySubsystem::Visibility);
        EXPECT_EQ(queued.allocated_bytes, allocated);
        EXPECT_EQ(queued.pending_retirement_bytes, allocated - before.allocated_bytes);
        device.cancel_recording();
    });
    device.wait_idle();
    auto const after = device.gpu_memory_snapshot().subsystem(MemorySubsystem::Visibility);
    EXPECT_EQ(after.allocated_bytes, before.allocated_bytes);
    EXPECT_EQ(after.pending_retirement_bytes, before.pending_retirement_bytes);
}

TEST(GraphicsResourceLifetimesGpu, DiscardReleasesExclusiveUploadBeforePriorFence) {
    using namespace tajs::graphics;
    Device           device(tajs::test::validation());
    std::array const submitted_bytes{std::byte{0x42}, std::byte{0x16}, std::byte{0x35}, std::byte{0x77}};
    std::array const discarded_bytes{std::byte{0x95}, std::byte{0x48}, std::byte{0x0b}, std::byte{0x02}};
    auto       readback = create_buffer(device.native(), submitted_bytes.size(), D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST);
    auto const live_uploads = [&] { return device.gpu_memory_snapshot().subsystem(MemorySubsystem::Upload).live_allocations; };
    auto const baseline = live_uploads();
    auto       submitted_source = device.upload(submitted_bytes);
    auto       discarded_source = device.upload(discarded_bytes);
    ASSERT_EQ(live_uploads(), baseline + 2U);

    run_with_gpu_held(device, [&] {
        auto& submitted = device.begin();
        device.retain_upload_targets(std::array{submitted_source.Get()});
        submitted.CopyBufferRegion(readback.Get(), 0, submitted_source.Get(), 0, submitted_bytes.size());
        device.submit(false);
        auto const prior = device.last_submission();

        auto& discarded = device.begin();
        device.retain_upload_targets(std::array{discarded_source.Get()});
        discarded.CopyBufferRegion(readback.Get(), 0, discarded_source.Get(), 0, discarded_bytes.size());
        discarded_source.Reset();
        EXPECT_EQ(live_uploads(), baseline + 2U);
        device.cancel_recording();

        ASSERT_FALSE(device.submission_complete(prior));
        EXPECT_EQ(live_uploads(), baseline + 1U);
    });
    device.wait_idle();
    submitted_source.Reset();
    EXPECT_EQ(live_uploads(), baseline);

    void*             data = nullptr;
    D3D12_RANGE const range{0, submitted_bytes.size()}, empty{};
    ASSERT_TRUE(SUCCEEDED(readback->Map(0, &range, &data)));
    EXPECT_TRUE(std::equal(submitted_bytes.begin(), submitted_bytes.end(), static_cast<std::byte const*>(data)));
    readback->Unmap(0, &empty);
}

TEST(GraphicsResourceLifetimesGpu, ConcurrentOptionalAllocations) {
    using namespace tajs::graphics;
    Device first(tajs::test::validation()), second(tajs::test::validation());
    EXPECT_EQ(&admission_mutex(first.native()), &admission_mutex(second.native()));
    auto const large = buffer_description(1024 * 1024, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    auto const reduced_desc = buffer_description(4096, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    auto const cost = first.native().GetResourceAllocationInfo(0, 1, &reduced_desc).SizeInBytes;
    auto const before = first.gpu_memory_snapshot();
    first.set_optional_growth_limit(cost);
    second.set_optional_growth_limit(0);
    auto allocate = [&](Device& device) {
        return create_optional_resource(device, large, D3D12_RESOURCE_STATE_COMMON, L"Bounded optional allocation",
                                        MemorySubsystem::Visibility, &reduced_desc);
    };
    auto other = std::async(std::launch::async, [&] { return allocate(second); });
    auto reduced = allocate(first);
    ASSERT_TRUE(reduced);
    EXPECT_EQ(reduced->GetDesc().Width, reduced_desc.Width);
    EXPECT_FALSE(other.get());
    auto const during = second.gpu_memory_snapshot();
    EXPECT_EQ(during.total.allocated_bytes, before.total.allocated_bytes + cost);
    EXPECT_EQ(during.admission.reductions, before.admission.reductions + 1);
    EXPECT_EQ(during.admission.denials, before.admission.denials + 1);
    EXPECT_EQ(during.admission.reserved_growth_bytes, 0U);
    EXPECT_EQ(during.admission.peak_requested_bytes, std::max(before.admission.peak_requested_bytes, large.Width));
    EXPECT_EQ(during.admission.peak_growth_bytes, std::max(before.admission.peak_growth_bytes, cost));
    run_with_gpu_held(first, [&] {
        first.begin();
        first.defer_release(std::array{reduced.Get(), reduced.Get()});
        first.submit(false);
        auto const sample = second.gpu_memory_snapshot();
        EXPECT_EQ(sample.total.pending_retirement_bytes, before.total.pending_retirement_bytes + cost);
        EXPECT_FALSE(allocate(second));
        EXPECT_EQ(reduced->GetDesc().Width, reduced_desc.Width);
    });
    first.wait_idle();
    // An independent owner still retains the same backing after the queue releases it.
    auto const retired = first.gpu_memory_snapshot();
    EXPECT_EQ(retired.total.pending_retirement_bytes, before.total.pending_retirement_bytes);
    // Recording can lazily allocate the queue's diagnostics timestamp buffer.
    auto const diagnostics =
        retired.subsystem(MemorySubsystem::Diagnostics).allocated_bytes - before.subsystem(MemorySubsystem::Diagnostics).allocated_bytes;
    EXPECT_EQ(retired.total.allocated_bytes, before.total.allocated_bytes + cost + diagnostics);
    auto const baseline = before.subsystem(MemorySubsystem::Visibility).allocated_bytes;
    EXPECT_EQ(retired.subsystem(MemorySubsystem::Visibility).allocated_bytes, baseline + cost);
    reduced.Reset();
    EXPECT_EQ(first.gpu_memory_snapshot().subsystem(MemorySubsystem::Visibility).allocated_bytes, baseline);
    second.set_optional_growth_limit(large.Width);
    auto next = allocate(second);
    ASSERT_TRUE(next);
    EXPECT_EQ(next->GetDesc().Width, large.Width);
    auto const final = second.gpu_memory_snapshot();
    EXPECT_EQ(final.admission.requested_bytes, large.Width);
    EXPECT_EQ(final.admission.charged_bytes, large.Width);
    EXPECT_GE(final.admission.peak_growth_bytes, large.Width);
}

TEST(GraphicsResourceLifetimesGpu, SharedStreamingRangeLimitIncludesPooledAndRetiringResources) {
    using namespace tajs::graphics;
    Device     first(tajs::test::validation()), second(tajs::test::validation());
    auto const before = first.gpu_memory_snapshot().streaming;
    EXPECT_EQ(before.limit_bytes, UINT64_MAX);
    struct RestoreLimit {
        Device&       device;
        std::uint64_t bytes;
        ~RestoreLimit() { device.set_streaming_allocation_limit(bytes); }
    } restore{first, before.limit_bytes};

    auto desc = buffer_description(4096, D3D12_RESOURCE_FLAG_NONE);
    desc.Alignment = D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT;
    auto const bytes = first.native().GetResourceAllocationInfo(0, 1, &desc).SizeInBytes;
    auto       required = create_buffer(first.native(), desc.Width, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COMMON,
                                        L"Required mesh page backing", MemorySubsystem::MeshPages);
    auto const backing = second.gpu_memory_snapshot().backing_bytes;
    EXPECT_EQ(second.gpu_memory_snapshot().streaming.allocated_bytes, before.allocated_bytes);
    first.set_streaming_allocation_limit(before.allocated_bytes + bytes);
    first.set_optional_growth_limit(0);
    second.set_optional_growth_limit(0);
    EXPECT_EQ(second.gpu_memory_snapshot().streaming.limit_bytes, before.allocated_bytes + bytes);

    auto allocate = [&](Device& device, MemorySubsystem group, AdmissionResult* outcome = nullptr) {
        return create_optional_resource(device, desc, D3D12_RESOURCE_STATE_COMMON, L"Streaming range", group, nullptr, nullptr, nullptr,
                                        false, outcome);
    };
    auto page = allocate(first, MemorySubsystem::MeshPages);
    ASSERT_TRUE(page);
    auto       alias = page;
    auto const loaded = second.gpu_memory_snapshot();
    EXPECT_EQ(loaded.backing_bytes, backing);
    EXPECT_EQ(loaded.admission.charged_bytes, 0U);
    EXPECT_EQ(loaded.streaming.allocated_bytes, before.allocated_bytes + bytes);
    EXPECT_EQ(loaded.streaming.peak_allocated_bytes, std::max(before.peak_allocated_bytes, before.allocated_bytes + bytes));
    EXPECT_FALSE(allocate(second, MemorySubsystem::Materials));
    EXPECT_EQ(second.gpu_memory_snapshot().streaming.denials, before.denials + 1);

    run_with_gpu_held(first, [&] {
        first.begin();
        first.defer_release(std::array{page.Get(), page.Get()});
        first.submit(false);
        auto const queued = first.last_submission();
        page.Reset();
        auto const held = second.gpu_memory_snapshot().streaming;
        EXPECT_EQ(held.allocated_bytes, before.allocated_bytes + bytes);
        EXPECT_EQ(held.pending_retirement_bytes, before.pending_retirement_bytes + bytes);
        EXPECT_FALSE(allocate(second, MemorySubsystem::Materials));
        EXPECT_FALSE(first.submission_complete(queued));
    });
    first.wait_idle();
    EXPECT_EQ(second.gpu_memory_snapshot().streaming.pending_retirement_bytes, before.pending_retirement_bytes);
    EXPECT_FALSE(allocate(second, MemorySubsystem::Materials));
    alias.Reset();
    EXPECT_EQ(second.gpu_memory_snapshot().streaming.allocated_bytes, before.allocated_bytes);
    auto mip = allocate(second, MemorySubsystem::Materials);
    ASSERT_TRUE(mip);
    EXPECT_EQ(first.gpu_memory_snapshot().streaming.allocated_bytes, before.allocated_bytes + bytes);
    EXPECT_EQ(first.gpu_memory_snapshot().streaming.denials, before.denials + 3);
    EXPECT_EQ(first.gpu_memory_snapshot().streaming.deferred, before.deferred + 3);
    mip.Reset();
    // One range left, two callers. Only the losing reader should signal
    // pressure, regardless of which wrapper updated diagnostics last.
    AdmissionResult mesh_result{}, mip_result{};
    auto            worker = std::async(std::launch::async, [&] { return allocate(second, MemorySubsystem::Materials, &mip_result); });
    page = allocate(first, MemorySubsystem::MeshPages, &mesh_result);
    mip = worker.get();
    ASSERT_NE(page.Get() != nullptr, mip.Get() != nullptr);
    EXPECT_EQ(mesh_result == AdmissionResult::Deferred, !page);
    EXPECT_EQ(mip_result == AdmissionResult::Deferred, !mip);
    EXPECT_EQ(first.gpu_memory_snapshot().streaming.allocated_bytes, before.allocated_bytes + bytes);
    EXPECT_EQ(first.gpu_memory_snapshot().streaming.peak_allocated_bytes,
              std::max(before.peak_allocated_bytes, before.allocated_bytes + bytes));
}

TEST(GraphicsResourceLifetimesGpu, StreamingLimitCanReduceDedicatedGrowth) {
    using namespace tajs::graphics;
    Device     device(tajs::test::validation());
    auto const before = device.gpu_memory_snapshot();
    struct RestoreLimit {
        Device&       device;
        std::uint64_t bytes;
        ~RestoreLimit() { device.set_streaming_allocation_limit(bytes); }
    } restore{device, before.streaming.limit_bytes};

    auto preferred = buffer_description(24ULL << 20, D3D12_RESOURCE_FLAG_NONE);
    auto reduced = buffer_description(20ULL << 20, D3D12_RESOURCE_FLAG_NONE);
    preferred.Alignment = reduced.Alignment = D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT;
    auto const bytes = device.native().GetResourceAllocationInfo(0, 1, &reduced).SizeInBytes;
    device.set_streaming_allocation_limit(before.streaming.allocated_bytes + bytes);
    auto allocate = [&](D3D12_RESOURCE_DESC const& desc, D3D12_RESOURCE_DESC const* fallback = nullptr) {
        return create_optional_resource(device, desc, D3D12_RESOURCE_STATE_COMMON, L"Streaming allocation", MemorySubsystem::MeshPages,
                                        fallback);
    };
    auto page = allocate(preferred, &reduced);
    ASSERT_TRUE(page);
    EXPECT_EQ(page->GetDesc().Width, reduced.Width);
    auto const admitted = device.gpu_memory_snapshot();
    EXPECT_EQ(admitted.admission.charged_bytes, bytes);
    EXPECT_EQ(admitted.admission.last, AdmissionResult::Reduced);
    EXPECT_EQ(admitted.streaming.allocated_bytes, before.streaming.allocated_bytes + bytes);
    EXPECT_EQ(admitted.streaming.denials, before.streaming.denials);
    EXPECT_FALSE(allocate(preferred));
    EXPECT_EQ(device.gpu_memory_snapshot().streaming.denials, before.streaming.denials + 1);
    EXPECT_EQ(device.gpu_memory_snapshot().streaming.deferred, before.streaming.deferred);
    EXPECT_FALSE(allocate(reduced));
    EXPECT_EQ(device.gpu_memory_snapshot().streaming.denials, before.streaming.denials + 2);
    EXPECT_EQ(device.gpu_memory_snapshot().streaming.deferred, before.streaming.deferred + 1);
    page.Reset();
    EXPECT_TRUE(allocate(reduced));
    EXPECT_EQ(device.gpu_memory_snapshot().streaming.allocated_bytes, before.streaming.allocated_bytes);
}

TEST(GraphicsResourceLifetimesGpu, SharedBackingCeilingIncludesFrameReplacementAndAliases) {
    using namespace tajs::graphics;
    using namespace tajs::renderer;
    Device first(tajs::test::validation()), second(tajs::test::validation());
    ASSERT_EQ(&first.native(), &second.native());
    // Warm every direct slot before sampling, so lazy diagnostics allocation
    // cannot add unrelated backing during the held submission.
    for (unsigned i = 0; i < CommandQueue::slot_count; ++i) {
        first.begin();
        first.submit();
    }
    first.wait_idle();

    DescriptorHeap rtvs(first.native(), D3D12_DESCRIPTOR_HEAP_TYPE_RTV, frame_layout::frame_rtv_count);
    DescriptorHeap dsvs(first.native(), D3D12_DESCRIPTOR_HEAP_TYPE_DSV, frame_layout::frame_dsv_count);
    DescriptorHeap srvs(first.native(), D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, frame_layout::material_texture_srv);
    FrameTargets   targets(first, rtvs, dsvs, srvs);
    auto const     baseline = first.gpu_memory_snapshot();
    struct RestorePolicy {
        Device&         device;
        ResidencyPolicy saved;
        ~RestorePolicy() { device.set_residency_policy(saved); }
    } restore{first, baseline.residency.policy};
    auto limit = [&](std::uint64_t bytes) {
        auto policy = restore.saved;
        policy.backing_limit_bytes = bytes;
        first.set_residency_policy(policy);
        EXPECT_EQ(second.gpu_memory_snapshot().residency.policy.backing_limit_bytes, bytes);
    };
    auto allocation_size = [&](D3D12_RESOURCE_DESC const& desc) {
        return first.native().GetResourceAllocationInfo(0, 1, &desc).SizeInBytes;
    };
    auto texture_size = [&](unsigned extent, DXGI_FORMAT format, D3D12_RESOURCE_FLAGS flags) {
        D3D12_RESOURCE_DESC const desc{.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D,
                                       .Alignment = 0,
                                       .Width = extent,
                                       .Height = extent,
                                       .DepthOrArraySize = 1,
                                       .MipLevels = 1,
                                       .Format = format,
                                       .SampleDesc = {1, 0},
                                       .Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN,
                                       .Flags = flags};
        return allocation_size(desc);
    };
    auto frame_depth_size = [&](unsigned extent) {
        return texture_size(extent, DXGI_FORMAT_R32_TYPELESS, D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL);
    };
    auto frame_preview_size = [&](unsigned extent) {
        return texture_size(extent, PreviewTexture::format, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET);
    };

    auto const large = buffer_description(20ULL << 20, D3D12_RESOURCE_FLAG_NONE);
    auto const small_desc = buffer_description(4096, D3D12_RESOURCE_FLAG_NONE);
    auto const large_bytes = allocation_size(large);
    auto       ray = [&] {
        return create_buffer(second.native(), large.Width, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COMMON, L"Required ray nodes",
                             MemorySubsystem::RayTracing);
    };
    constexpr D3D12_CLEAR_VALUE shadow_clear{.Format = DXGI_FORMAT_D32_FLOAT, .DepthStencil = {1.0F, 0}};
    auto                        shadow = [&] {
        return create_texture_2d(second.native(), 512, 512, DXGI_FORMAT_R32_TYPELESS, D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL,
                                 D3D12_RESOURCE_STATE_DEPTH_WRITE, &shadow_clear, L"Required shadow depth", MemorySubsystem::Shadows);
    };
    auto mesh_page = [&](D3D12_RESOURCE_DESC const& desc) {
        return create_optional_resource(second, desc, D3D12_RESOURCE_STATE_COMMON, L"Optional mesh page", MemorySubsystem::MeshPages);
    };

    auto pool_seed = create_buffer(first.native(), small_desc.Width, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COMMON, L"Pool seed");
    auto const pooled = first.gpu_memory_snapshot();
    ASSERT_GT(pooled.backing_bytes, pooled.total.allocated_bytes + allocation_size(small_desc));
    limit(pooled.backing_bytes);
    auto reused = mesh_page(small_desc);
    ASSERT_TRUE(reused);
    EXPECT_EQ(second.gpu_memory_snapshot().backing_bytes, pooled.backing_bytes);
    EXPECT_THROW(static_cast<void>(ray()), GpuResourceOutOfMemory);
    EXPECT_THROW(static_cast<void>(shadow()), GpuResourceOutOfMemory);
    EXPECT_FALSE(mesh_page(large));
    EXPECT_EQ(second.gpu_memory_snapshot().backing_bytes, pooled.backing_bytes);
    EXPECT_EQ(second.gpu_memory_snapshot().residency.denials, pooled.residency.denials + 3);

    auto const         ray_shadow = large_bytes + frame_depth_size(512);
    constexpr unsigned old_extent = 256, next_extent = 512;
    auto const         old_frames = frame_depth_size(old_extent) + frame_preview_size(old_extent);
    auto const         next_frames = frame_depth_size(next_extent) + frame_preview_size(next_extent);
    auto const         active_backing = pooled.backing_bytes + ray_shadow + old_frames;
    auto const         replacing_backing = active_backing + next_frames;
    limit(active_backing);
    auto nodes = ray();
    auto shadow_depth = shadow();
    ASSERT_TRUE(targets.resize(old_extent, old_extent));
    ASSERT_EQ(first.gpu_memory_snapshot().backing_bytes, active_backing);
    auto old_preview = targets.preview_;

    // Resize admits depth and preview separately. Let depth fit, deny
    // preview, and verify that the published pair survives the failure.
    limit(replacing_backing - 1);
    EXPECT_THROW(targets.resize(next_extent, next_extent), GpuResourceOutOfMemory);
    EXPECT_EQ(targets.preview_.Get(), old_preview.Get());
    EXPECT_EQ(targets.view_depth_->GetDesc().Width, old_extent);
    ASSERT_EQ(second.gpu_memory_snapshot().backing_bytes, active_backing);
    EXPECT_EQ(second.gpu_memory_snapshot().residency.denials, pooled.residency.denials + 4);
    auto const before_replacement = first.gpu_memory_snapshot().residency.peak_backing_bytes;
    limit(replacing_backing);
    run_with_gpu_held(first, [&] {
        first.begin();
        first.submit(false);
        auto const fence = first.last_submission();
        ASSERT_TRUE(targets.resize(next_extent, next_extent));
        ASSERT_NE(targets.preview_.Get(), old_preview.Get());
        auto const overlap = second.gpu_memory_snapshot();
        EXPECT_EQ(overlap.backing_bytes, replacing_backing);
        EXPECT_EQ(overlap.residency.peak_backing_bytes, std::max(before_replacement, replacing_backing));
        EXPECT_EQ(overlap.subsystem(MemorySubsystem::FrameTargets).pending_retirement_bytes, old_frames);
        EXPECT_FALSE(mesh_page(large));
        EXPECT_FALSE(first.submission_complete(fence));
    });
    first.wait_idle();
    auto const after_fence = second.gpu_memory_snapshot();
    EXPECT_EQ(after_fence.subsystem(MemorySubsystem::FrameTargets).pending_retirement_bytes, 0U);
    EXPECT_EQ(after_fence.backing_bytes, replacing_backing - frame_depth_size(old_extent));
    old_preview.Reset();
    auto const after_alias = second.gpu_memory_snapshot();
    EXPECT_EQ(after_alias.backing_bytes, replacing_backing - old_frames);
    EXPECT_EQ(after_alias.residency.peak_backing_bytes, std::max(before_replacement, replacing_backing));

    // Leave room for one dedicated block shared by the mesh and ray callers.
    limit(after_alias.backing_bytes + large_bytes);
    auto page = mesh_page(large);
    ASSERT_TRUE(page);
    EXPECT_EQ(first.gpu_memory_snapshot().backing_bytes, after_alias.backing_bytes + large_bytes);
    EXPECT_THROW(static_cast<void>(ray()), GpuResourceOutOfMemory);
    page.Reset();
    EXPECT_TRUE(ray());

    // The last physical block must have a single winner even when a
    // required buffer and an optional range race through different wrappers.
    auto const denials = first.gpu_memory_snapshot().residency.denials;
    auto       worker = std::async(std::launch::async, [&] {
        try {
            return ray();
        } catch (GpuResourceOutOfMemory const&) {
            return decltype(ray()){};
        }
    });
    auto       competing_page =
        create_optional_resource(first, large, D3D12_RESOURCE_STATE_COMMON, L"Competing page", MemorySubsystem::MeshPages);
    auto competing_ray = worker.get();
    EXPECT_NE(competing_ray.Get() != nullptr, competing_page.Get() != nullptr);
    auto const contested = first.gpu_memory_snapshot();
    EXPECT_EQ(contested.backing_bytes, after_alias.backing_bytes + large_bytes);
    EXPECT_EQ(contested.residency.denials, denials + 1);
}

TEST(GraphicsResourceLifetimesGpu, MemoryPressure) {
    using namespace tajs;
    using graphics::MemorySubsystem;
    auto options = graphics::graphics_diagnostics_options();
    struct RestoreOptions {
        graphics::GraphicsDiagnosticsOptions saved;
        ~RestoreOptions() { graphics::configure_graphics_diagnostics(saved); }
    } restore{options};
    options.resource_events = false;
    options.gpu_timestamps = false;
    graphics::configure_graphics_diagnostics(options);

    graphics::Device                                          device(test::validation());
    auto const                                                initial = device.gpu_memory_snapshot();
    constexpr unsigned                                        count = 16U;
    constexpr std::uint64_t                                   size = 4U * 1024U * 1024U;
    std::array<Microsoft::WRL::ComPtr<ID3D12Resource>, count> buffers;
    std::array<ID3D12Resource*, count>                        resources{};
    std::uint64_t                                             allocated = 0;
    for (unsigned index = 0U; index < count; ++index) {
        buffers[index] = graphics::create_buffer(device.native(), size, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COMMON,
                                                 L"GPU memory pressure test", MemorySubsystem::Geometry);
        resources[index] = buffers[index].Get();
        auto const desc = resources[index]->GetDesc();
        auto const bytes = device.native().GetResourceAllocationInfo(0, 1, &desc).SizeInBytes;
        ASSERT_GE(bytes, size);
        ASSERT_NE(bytes, std::numeric_limits<std::uint64_t>::max());
        allocated += bytes;
    }

    // A second engine owner of the same native D3D12 device must observe the same ledger.
    {
        graphics::Device second(test::validation());
        auto const       sample = second.gpu_memory_snapshot();
        EXPECT_EQ(sample.total.allocated_bytes, initial.total.allocated_bytes + allocated);
    }

    auto const peak = device.gpu_memory_snapshot();
    auto const baseline = initial.subsystem(MemorySubsystem::Geometry);
    auto const loaded = peak.subsystem(MemorySubsystem::Geometry);
    EXPECT_EQ(loaded.live_allocations, baseline.live_allocations + count);
    EXPECT_EQ(loaded.allocation_count, baseline.allocation_count + count);
    EXPECT_EQ(loaded.allocated_bytes, baseline.allocated_bytes + allocated);
    EXPECT_EQ(loaded.unmeasured_allocations, baseline.unmeasured_allocations);
    EXPECT_GE(loaded.peak_allocated_bytes, loaded.allocated_bytes);
    EXPECT_GE(peak.total.peak_allocated_bytes, peak.total.allocated_bytes);
    EXPECT_EQ(peak.total.allocated_bytes, initial.total.allocated_bytes + allocated);
    if (peak.local) {
        EXPECT_GE(peak.local->peak_usage_bytes, peak.local->current.usage_bytes);
        std::cout << "DXGI local bytes " << peak.local->current.usage_bytes << " of " << peak.local->current.budget_bytes
                  << ", sampled peak " << peak.local->peak_usage_bytes << '\n';
    }

    run_with_gpu_held(device, [&] {
        device.begin();
        device.defer_release(resources);
        device.submit(false);
        buffers = {};
        auto const queued = device.gpu_memory_snapshot().subsystem(MemorySubsystem::Geometry);
        EXPECT_EQ(queued.allocated_bytes, loaded.allocated_bytes);
        EXPECT_EQ(queued.pending_retirement_bytes, baseline.pending_retirement_bytes + allocated);
        EXPECT_EQ(queued.live_allocations, loaded.live_allocations);
    });
    device.wait_idle();
    auto const retired = device.gpu_memory_snapshot();
    EXPECT_EQ(retired.total.allocated_bytes, initial.total.allocated_bytes);
    EXPECT_EQ(retired.total.live_allocations, initial.total.live_allocations);
    EXPECT_EQ(retired.total.peak_allocated_bytes, peak.total.peak_allocated_bytes);
    EXPECT_EQ(retired.total.pending_retirement_bytes, initial.total.pending_retirement_bytes);
    EXPECT_EQ(retired.subsystem(MemorySubsystem::Geometry).allocation_count, loaded.allocation_count);
    if (peak.local && retired.local) {
        EXPECT_GE(retired.local->peak_usage_bytes, peak.local->peak_usage_bytes);
    }
    std::cout << "Pressure added " << loaded.live_allocations - baseline.live_allocations << " allocations / " << allocated
              << " bytes; retired bytes " << retired.total.allocated_bytes << '\n';
}

TEST(GraphicsResourceLifetimesGpu, SceneMemoryCycles) {
    using namespace tajs;
    using graphics::MemorySubsystem;
    auto const       opened = scene::open_scene(test::lab_level("NativeTextured.tscene"));
    auto const       world = scene::extract_render_world(opened.document, opened.assets);
    graphics::Device device(test::validation());
    // Warm the device-owned timestamp readbacks before measuring scene ownership.
    for (unsigned slot = 0; slot < graphics::CommandQueue::slot_count; ++slot) {
        device.begin();
        device.submit();
    }
    auto const device_only = device.gpu_memory_snapshot();
    auto       resources = std::make_shared<renderer::RenderResources>(device);
    // This immutable lookup belongs to the shared owner and should survive
    // every viewer, then leave the ledger when the owner is released.
    ASSERT_TRUE(resources->environment_ggx().resource);
    device.wait_idle();
    auto const initial = device.gpu_memory_snapshot();
    auto const allocated = [](graphics::GpuMemorySnapshot const& snapshot) {
        return snapshot.total.allocated_bytes - snapshot.subsystem(MemorySubsystem::Upload).allocated_bytes;
    };
    auto const live = [](graphics::GpuMemorySnapshot const& snapshot) {
        return snapshot.total.live_allocations - snapshot.subsystem(MemorySubsystem::Upload).live_allocations;
    };
    auto const& initial_scene = initial.subsystem(MemorySubsystem::Scene);
    auto const& device_scene = device_only.subsystem(MemorySubsystem::Scene);
    ASSERT_GT(initial_scene.allocated_bytes, device_scene.allocated_bytes);
    auto const shared_lookup_bytes = initial_scene.allocated_bytes - device_scene.allocated_bytes;
    EXPECT_EQ(initial_scene.live_allocations, device_scene.live_allocations + 1U);
    EXPECT_EQ(allocated(initial), allocated(device_only) + shared_lookup_bytes);
    EXPECT_EQ(live(initial), live(device_only) + 1U);
    auto const    assets = test::shader_assets();
    auto const    frame = renderer::FrameOptions{.ambient_occlusion = false, .gpu_frustum_culling = false};
    std::uint64_t previous_peak = initial.total.peak_allocated_bytes;
    for (unsigned cycle = 0; cycle < 3U; ++cycle) {
        {
            renderer::Renderer viewer(device, assets, resources);
            viewer.resize(128U + cycle * 64U, 96U + cycle * 48U);
            auto const uploads = viewer.set_world(world, false);
            ASSERT_GT(uploads.mesh_uploads, 0U);
            ASSERT_GT(uploads.texture_uploads, 0U);
            viewer.draw(world.camera, frame);
            auto const loaded = device.gpu_memory_snapshot();
            EXPECT_GT(loaded.subsystem(MemorySubsystem::Geometry).allocated_bytes, 0U);
            EXPECT_GT(loaded.subsystem(MemorySubsystem::Materials).allocated_bytes, 0U);
            EXPECT_GT(loaded.subsystem(MemorySubsystem::FrameTargets).allocated_bytes, 0U);
            EXPECT_GT(loaded.subsystem(MemorySubsystem::Shadows).allocated_bytes, 0U);
            EXPECT_GE(loaded.total.peak_allocated_bytes, previous_peak);
            previous_peak = loaded.total.peak_allocated_bytes;
            static_cast<void>(viewer.set_world({}, false));
            device.wait_idle();
        }
        device.wait_idle();
        resources->prune();
        auto const closed = device.gpu_memory_snapshot();
        EXPECT_EQ(closed.total.unmeasured_allocations, initial.total.unmeasured_allocations);
        EXPECT_EQ(allocated(closed), allocated(initial));
        EXPECT_EQ(live(closed), live(initial));
        EXPECT_EQ(closed.subsystem(MemorySubsystem::Scene).allocated_bytes, initial_scene.allocated_bytes);
        EXPECT_EQ(closed.subsystem(MemorySubsystem::Scene).live_allocations, initial_scene.live_allocations);
        EXPECT_EQ(closed.total.pending_retirement_bytes, initial.total.pending_retirement_bytes);
        EXPECT_GE(closed.total.peak_allocated_bytes, previous_peak);
        std::cout << "Scene cycle " << cycle + 1U << " closed at " << closed.total.allocated_bytes << " committed bytes, peak "
                  << closed.total.peak_allocated_bytes << '\n';
    }
    resources.reset();
    device.wait_idle();
    auto const released = device.gpu_memory_snapshot();
    EXPECT_EQ(allocated(released), allocated(device_only));
    EXPECT_EQ(live(released), live(device_only));
    EXPECT_EQ(released.total.pending_retirement_bytes, device_only.total.pending_retirement_bytes);
    EXPECT_EQ(released.total.unmeasured_allocations, device_only.total.unmeasured_allocations);
    std::cout << "Shared environment GGX lookup released " << shared_lookup_bytes << " committed bytes\n";
}

TEST(GraphicsResourceLifetimesGpu, FreshCopiesBypassBusyDirectSlots) {
    using namespace tajs::graphics;
    for (unsigned bytes_per_stream : {65536U, 4096U}) {
        SCOPED_TRACE(bytes_per_stream);
        Device                 device(tajs::test::validation());
        std::vector<std::byte> first(bytes_per_stream, std::byte{0x42});
        std::vector<std::byte> second(bytes_per_stream / 4, std::byte{0x75});
        std::array const       tail{std::span<std::byte const>(second)};
        std::array const       requests{
            StaticBufferUpload{.bytes = first, .final_state = D3D12_RESOURCE_STATE_COPY_SOURCE, .additional = tail, .reserve_tail = true},
            StaticBufferUpload{.bytes = second, .final_state = D3D12_RESOURCE_STATE_COPY_SOURCE, .reserve_tail = true}};
        std::vector<Microsoft::WRL::ComPtr<ID3D12Resource>> buffers;
        tajs::test::run_with_gpu_held(device, [&] {
            for (unsigned i = 0; i < CommandQueue::slot_count; ++i) {
                static_cast<void>(device.begin());
                device.submit(false);
            }
            auto const sequence = device.last_submission();
            buffers = upload_fresh_buffers(device, requests);
            EXPECT_EQ(device.last_submission(), sequence);
            EXPECT_EQ(device.upload_staging_stats().copy_submissions, 1U);
        });
        ASSERT_EQ(buffers.size(), 2U);
        EXPECT_GT(buffers[0]->GetDesc().Width, first.size() + second.size());
        EXPECT_GT(buffers[1]->GetDesc().Width, second.size());
        auto const size = first.size() + second.size() * 2;
        EXPECT_EQ(device.upload_staging_stats().copy_bytes, size);
        auto  readback = create_buffer(device.native(), size, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST);
        auto& list = device.begin();
        list.CopyBufferRegion(readback.Get(), 0, buffers[0].Get(), 0, first.size() + second.size());
        list.CopyBufferRegion(readback.Get(), first.size() + second.size(), buffers[1].Get(), 0, second.size());
        device.submit();
        void*             data = nullptr;
        D3D12_RANGE const range{0, size}, empty{0, 0};
        ASSERT_TRUE(SUCCEEDED(readback->Map(0, &range, &data)));
        auto const* bytes = static_cast<std::byte const*>(data);
        EXPECT_TRUE(std::equal(first.begin(), first.end(), bytes));
        EXPECT_TRUE(std::equal(second.begin(), second.end(), bytes + first.size()));
        EXPECT_TRUE(std::equal(second.begin(), second.end(), bytes + first.size() + second.size()));
        readback->Unmap(0, &empty);
        // A predecessor may still be read by graphics. This edit must preserve
        // ordering on the original direct queue even at the async threshold.
        StaticBufferUpload edit{.bytes = first, .final_state = D3D12_RESOURCE_STATE_COPY_SOURCE, .predecessor = buffers[0].Get()};
        auto               replacement = upload_static_buffers(device, std::span(&edit, 1));
        device.wait_idle();
        EXPECT_EQ(replacement.size(), 1U);
        EXPECT_EQ(device.upload_staging_stats().copy_submissions, 1U);
    }
}

TEST(GraphicsResourceLifetimesGpu, SparseTexturePrefix) {
    using namespace tajs::graphics;
    Device device(tajs::test::validation());
    if (device.capabilities().tiled_resources < D3D12_TILED_RESOURCES_TIER_2)
        GTEST_SKIP() << "Sparse suffix promotion requires tier 2";
    auto upload = [&](unsigned start, unsigned end, SampledTexture const* tail) {
        std::vector<tajs::core::TextureMip> levels;
        std::vector<std::uint8_t>           bytes;
        for (auto i = start; i < end; ++i) {
            auto side = 512U >> i;
            levels.push_back({side, side, 4U * side, side, bytes.size()});
            bytes.resize(bytes.size() + side * side * 4, static_cast<std::uint8_t>(i + 1));
        }
        SampledTextureUpload request{.format = DXGI_FORMAT_R8G8B8A8_UNORM,
                                     .mips = levels,
                                     .bytes = bytes,
                                     .subsystem = MemorySubsystem::Materials,
                                     .virtual_width = 512,
                                     .virtual_height = 512,
                                     .virtual_levels = 10};
        return tail ? promote_sampled_texture(device, request, *tail) : upload_sampled_textures(device, std::span(&request, 1U)).front();
    };
    auto coarse = upload(3, 10, nullptr);
    device.wait_idle();
    auto const baseline_memory = device.gpu_memory_snapshot();
    auto const baseline = baseline_memory.subsystem(MemorySubsystem::Materials);
    auto const baseline_streaming = baseline_memory.streaming;
    auto       middle = upload(2, 3, &coarse);
    ASSERT_GT(middle.mapped_tiles, 0U);
    EXPECT_EQ(middle.first_mip, 2U);
    device.wait_idle();
    constexpr auto           tile = std::uint64_t{D3D12_TILED_RESOURCE_TILE_SIZE_IN_BYTES};
    D3D12_SUBRESOURCE_TILING middle_start{};
    UINT                     total_tiles = 0, subresource_count = 1;
    device.native().GetResourceTiling(middle.resource.Get(), &total_tiles, nullptr, nullptr, &subresource_count, middle.first_mip,
                                      &middle_start);
    ASSERT_GT(middle_start.StartTileIndexInOverallResource, 0U);
    ASSERT_LT(middle_start.StartTileIndexInOverallResource, total_tiles);
    auto const middle_bytes = (total_tiles - middle_start.StartTileIndexInOverallResource) * tile;
    EXPECT_EQ(middle.mapped_tiles * tile, middle_bytes);
    auto const before_backing_denial = device.gpu_memory_snapshot();
    auto       policy = before_backing_denial.residency.policy;
    policy.backing_limit_bytes = before_backing_denial.backing_bytes + middle_start.StartTileIndexInOverallResource * tile - 1U;
    // Allow the exact sparse prefix but rule out a larger replacement
    // in existing pool slack. Only new backing is short by one byte.
    device.set_streaming_allocation_limit(before_backing_denial.streaming.allocated_bytes +
                                          middle_start.StartTileIndexInOverallResource * tile);
    device.set_residency_policy(policy);
    auto blocked = upload(0, 2, &middle);
    device.set_residency_policy(before_backing_denial.residency.policy);
    EXPECT_FALSE(blocked.resource);
    auto const backing_denied = device.gpu_memory_snapshot();
    EXPECT_EQ(backing_denied.backing_bytes, before_backing_denial.backing_bytes);
    EXPECT_GT(backing_denied.residency.denials, before_backing_denial.residency.denials);

    device.set_streaming_allocation_limit(baseline_streaming.allocated_bytes + middle_bytes);
    auto rejected = upload(0, 2, &middle);
    EXPECT_FALSE(rejected.resource);
    auto const limited = device.gpu_memory_snapshot().streaming;
    EXPECT_GT(limited.denials, baseline_streaming.denials);
    EXPECT_EQ(limited.allocated_bytes, baseline_streaming.allocated_bytes + middle_bytes);
    device.set_streaming_allocation_limit(baseline_streaming.limit_bytes);
    SampledTexture full;
    run_with_gpu_held(device, [&] {
        device.begin();
        device.defer_release(std::array{middle.resource.Get(), middle.resource.Get()});
        device.submit(false);
        auto const held = device.gpu_memory_snapshot().subsystem(MemorySubsystem::Materials);
        EXPECT_EQ(held.allocated_bytes, baseline.allocated_bytes + middle_bytes);
        EXPECT_EQ(held.pending_retirement_bytes, baseline.pending_retirement_bytes + middle_bytes);
        // A live view still owns the same underlying resource and can grow
        // disjoint mips while earlier readers keep the backing retirement-held.
        full = upload(0, 2, &middle);
        require(full.resource.Get() == middle.resource.Get() && full.mapped_tiles > middle.mapped_tiles,
                "Sparse texture did not grow in place while held.");
        EXPECT_EQ(full.mapped_tiles, total_tiles);
        auto const grown = device.gpu_memory_snapshot().subsystem(MemorySubsystem::Materials);
        EXPECT_EQ(grown.allocated_bytes, baseline.allocated_bytes + full.mapped_tiles * tile);
        EXPECT_EQ(grown.pending_retirement_bytes, baseline.pending_retirement_bytes + full.mapped_tiles * tile);
        auto const streaming = device.gpu_memory_snapshot().streaming;
        EXPECT_EQ(streaming.allocated_bytes, baseline_streaming.allocated_bytes + full.mapped_tiles * tile);
        EXPECT_EQ(streaming.pending_retirement_bytes, baseline_streaming.pending_retirement_bytes + full.mapped_tiles * tile);
    });
    device.wait_idle();
    auto const full_bytes = total_tiles * tile;
    auto const drained = device.gpu_memory_snapshot().subsystem(MemorySubsystem::Materials);
    EXPECT_EQ(drained.pending_retirement_bytes, baseline.pending_retirement_bytes);
    EXPECT_EQ(drained.allocated_bytes, baseline.allocated_bytes + full_bytes);
    EXPECT_EQ(full.first_mip, 0U);
    auto  readback = create_buffer(device.native(), 5120, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST, L"Mip samples");
    auto& list = device.begin();
    Device::transition(list, *full.resource.Get(), SampledTexture::read_state, D3D12_RESOURCE_STATE_COPY_SOURCE);
    for (UINT i = 0; i < 10; ++i) {
        D3D12_TEXTURE_COPY_LOCATION src{
            .pResource = full.resource.Get(), .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, .SubresourceIndex = i};
        D3D12_TEXTURE_COPY_LOCATION dst{.pResource = readback.Get(),
                                        .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT,
                                        .PlacedFootprint = {i * 512U, {DXGI_FORMAT_R8G8B8A8_UNORM, 1, 1, 1, 256}}};
        D3D12_BOX                   box{0, 0, 0, 1, 1, 1};
        list.CopyTextureRegion(&dst, 0, 0, 0, &src, &box);
    }
    device.submit(true);
    void* data = nullptr;
    ASSERT_TRUE(SUCCEEDED(readback->Map(0, nullptr, &data)));
    for (unsigned i = 0; i < 10; ++i)
        EXPECT_EQ(static_cast<std::uint8_t*>(data)[i * 512U], i + 1);
    readback->Unmap(0, nullptr);

    GpuMemorySnapshot retiring;
    run_with_gpu_held(device, [&] {
        device.begin();
        device.defer_release(std::array{middle.resource.Get(), full.resource.Get()});
        device.submit(false);
        middle.resource.Reset();
        full.resource.Reset();
        retiring = device.gpu_memory_snapshot();
        auto const& materials = retiring.subsystem(MemorySubsystem::Materials);
        EXPECT_EQ(materials.allocated_bytes, baseline.allocated_bytes + full_bytes);
        EXPECT_EQ(materials.pending_retirement_bytes, baseline.pending_retirement_bytes + full_bytes);
    });
    device.wait_idle();
    auto const after = device.gpu_memory_snapshot();
    EXPECT_EQ(after.subsystem(MemorySubsystem::Materials).allocated_bytes, baseline.allocated_bytes);
    EXPECT_EQ(after.subsystem(MemorySubsystem::Materials).pending_retirement_bytes, baseline.pending_retirement_bytes);
    EXPECT_EQ(after.streaming.allocated_bytes, baseline_streaming.allocated_bytes);
    EXPECT_EQ(after.streaming.pending_retirement_bytes, baseline_streaming.pending_retirement_bytes);
    EXPECT_GE(retiring.backing_bytes, after.backing_bytes + full_bytes);
    EXPECT_GT(retiring.block_count, after.block_count);
}

TEST(GraphicsResourceLifetimesGpu, ReservedGeometryPageRemap) {
    using namespace tajs::graphics;
    Device device(tajs::test::validation());
    if (device.capabilities().tiled_resources < D3D12_TILED_RESOURCES_TIER_1)
        GTEST_SKIP() << "Reserved geometry buffers require tiled resources";
    constexpr UINT64                       tile = D3D12_TILED_RESOURCE_TILE_SIZE_IN_BYTES;
    auto                                   desc = buffer_description(4 * tile, D3D12_RESOURCE_FLAG_NONE);
    Microsoft::WRL::ComPtr<ID3D12Resource> buffer;
    Microsoft::WRL::ComPtr<ID3D12Device10> enhanced;
    ASSERT_TRUE(SUCCEEDED(device.native().QueryInterface(IID_PPV_ARGS(&enhanced))));
    ASSERT_TRUE(SUCCEEDED(
        enhanced->CreateReservedResource2(&desc, D3D12_BARRIER_LAYOUT_UNDEFINED, nullptr, nullptr, 0, nullptr, IID_PPV_ARGS(&buffer))));
    D3D12_HEAP_DESC heap_desc{};
    heap_desc.SizeInBytes = 2 * tile;
    heap_desc.Properties.Type = D3D12_HEAP_TYPE_DEFAULT;
    heap_desc.Properties.CreationNodeMask = heap_desc.Properties.VisibleNodeMask = 1;
    heap_desc.Flags = D3D12_HEAP_FLAG_ALLOW_ONLY_BUFFERS;
    Microsoft::WRL::ComPtr<ID3D12Heap> backing;
    ASSERT_TRUE(SUCCEEDED(device.native().CreateHeap(&heap_desc, IID_PPV_ARGS(&backing))));
    auto const                    address = buffer->GetGPUVirtualAddress();
    std::array<unsigned, 3> const markers{0x12345678, 0xdeadbeef, 0x76543210};
    auto                          upload = device.upload(std::as_bytes(std::span(markers)));
    auto         readback = create_buffer(device.native(), 4 * sizeof(unsigned), D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST);
    CommandQueue queue(device.native());
    auto         map = [&](ID3D12CommandQueue& target_queue, UINT page, UINT slot, bool resident) {
        D3D12_TILED_RESOURCE_COORDINATE const start{page, 0, 0, 0};
        auto const                            flag = resident ? D3D12_TILE_RANGE_FLAG_NONE : D3D12_TILE_RANGE_FLAG_NULL;
        UINT const                            one = 1;
        target_queue.UpdateTileMappings(buffer.Get(), 1, &start, nullptr, resident ? backing.Get() : nullptr, 1, &flag, &slot, &one,
                                        D3D12_TILE_MAPPING_FLAG_NONE);
    };
    // Page zero stays pinned. Queue ordering protects the first draw's
    // payload while the same physical tile is recycled for a new page.
    map(queue.native(), 0, 0, true);
    for (UINT pass = 0; pass < 2; ++pass) {
        if (pass)
            map(queue.native(), 1, 0, false);
        UINT const page = pass ? 3 : 1;
        map(queue.native(), page, 1, true);
        auto& list = queue.begin();
        if (pass) {
            Device::transition(list, *buffer.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
        }
        if (!pass)
            list.CopyBufferRegion(buffer.Get(), 0, upload.Get(), 0, 4);
        list.CopyBufferRegion(buffer.Get(), page * tile, upload.Get(), (pass + 1) * 4, 4);
        Device::transition(list, *buffer.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COPY_SOURCE);
        list.CopyBufferRegion(readback.Get(), pass * 8, buffer.Get(), 0, 4);
        list.CopyBufferRegion(readback.Get(), pass * 8 + 4, buffer.Get(), page * tile, 4);
        queue.execute();
        queue.retire(pass == 1);
    }
    EXPECT_EQ(buffer->GetGPUVirtualAddress(), address);
    void*             data = nullptr;
    D3D12_RANGE const range{0, 16}, empty{0, 0};
    ASSERT_TRUE(SUCCEEDED(readback->Map(0, &range, &data)));
    auto const* words = static_cast<unsigned const*>(data);
    for (unsigned i = 0; i < 2; ++i) {
        EXPECT_EQ(words[i * 2], markers[0]);
        EXPECT_EQ(words[i * 2 + 1], markers[i + 1]);
    }
    readback->Unmap(0, &empty);

    device.begin();
    device.submit();
    auto const prior = device.last_submission();
    run_with_gpu_held(device, [&] {
        device.begin();
        map(device.mapping_queue().retain_mapping_target(*buffer.Get()), 3, 0, false);
        device.cancel_recording();
        EXPECT_TRUE(device.submission_complete(prior));
        EXPECT_GT(device.last_submission(), prior);
        EXPECT_FALSE(device.submission_complete(device.last_submission()));
    });
    device.wait_idle();
    EXPECT_TRUE(device.submission_complete(device.last_submission()));

    // A copy recording can fail after submitting a mapping but before
    // submitting its list. No later graphics command need wait for this copy.
    Microsoft::WRL::ComPtr<ID3D12Fence> gate;
    ASSERT_TRUE(SUCCEEDED(device.native().CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&gate))));
    CommandQueue* copy = nullptr;
    auto const    fail_after_mapping = [&](CommandQueue& commands, ID3D12GraphicsCommandList&, ID3D12Resource&) {
        copy = &commands;
        check(commands.native().Wait(gate.Get(), 1), "Hold copy queue");
        map(commands.retain_mapping_target(*buffer.Get()), 0, 0, false);
        throw std::logic_error("Discard after mapping");
    };
    std::array destinations{buffer};
    EXPECT_THROW(static_cast<void>(device.copy_queue().try_copy(
                     device, [](ID3D12Resource&) {}, destinations, 4, fail_after_mapping)),
                 std::logic_error);
    ASSERT_NE(copy, nullptr);
    auto const mapping = copy->last_submission();
    EXPECT_GT(mapping, 0U);
    EXPECT_FALSE(copy->submission_complete(mapping));
    std::jthread release([&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        EXPECT_TRUE(SUCCEEDED(gate->Signal(1)));
    });
    device.wait_idle();
    EXPECT_TRUE(copy->submission_complete(mapping)) << "Device idle must cover canceled copy mappings";
}

TEST(GraphicsResourceLifetimesGpu, FramePollingReleasesLastCompletedCopy) {
    using namespace tajs::graphics;
    for (bool idle : {true, false}) {
        SCOPED_TRACE(idle ? "idle polling" : "frame admission");
        Device     device(tajs::test::validation());
        auto const before = device.gpu_memory_snapshot();
        run_with_gpu_held(device, [&] {
            device.begin();
            device.submit(false);
            auto const held = device.last_submission();
            std::array destinations{create_buffer(device.native(), 4096, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COMMON,
                                                  L"Abandoned upload", MemorySubsystem::Visibility)};
            ASSERT_TRUE(device.copy_queue().try_copy(
                device, [](ID3D12Resource&) {}, destinations, 4096,
                [&](CommandQueue& copy, ID3D12GraphicsCommandList& list, ID3D12Resource& staging) {
                    check(copy.native().Wait(&device.submission_fence(), held), "Hold copy behind direct submission");
                    list.CopyBufferRegion(destinations.front().Get(), 0, &staging, 0, 4096);
                }));
            destinations.front().Reset();
            ASSERT_NE(device.try_begin_frame(), nullptr);
            device.submit(false);
            device.collect_diagnostics();
            auto const pending = device.gpu_memory_snapshot();
            for (auto owner : {MemorySubsystem::Visibility, MemorySubsystem::Upload})
                EXPECT_EQ(pending.subsystem(owner).live_allocations, before.subsystem(owner).live_allocations + 1);
        });
        // The direct queue waits for the copy. No subsequent upload or device drain should be required.
        auto const last = device.last_submission();
        if (auto wake = device.submission_event(last))
            ASSERT_EQ(WaitForSingleObject(wake, 5000), WAIT_OBJECT_0);
        ASSERT_TRUE(device.submission_complete(last));
        if (idle) {
            device.collect_diagnostics();
        } else {
            ASSERT_NE(device.try_begin_frame(), nullptr);
            device.cancel_recording();
        }
        auto const after = device.gpu_memory_snapshot();
        for (auto owner : {MemorySubsystem::Visibility, MemorySubsystem::Upload})
            EXPECT_EQ(after.subsystem(owner).live_allocations, before.subsystem(owner).live_allocations);
    }
}

TEST(GraphicsResourceLifetimesGpu, SmallBuffersShareBackingThroughLastReference) {
    using namespace tajs::graphics;
    Device                                              device(tajs::test::validation());
    auto                                                before = device.gpu_memory_snapshot();
    std::vector<Microsoft::WRL::ComPtr<ID3D12Resource>> buffers;
    for (unsigned i = 0; i < 64; i++)
        buffers.push_back(create_buffer(device.native(), 4096, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COMMON, L"Pooled",
                                        MemorySubsystem::Visibility));
    auto peak = device.gpu_memory_snapshot();
    EXPECT_EQ(peak.total.live_allocations, before.total.live_allocations + 64);
    EXPECT_LT(peak.block_count, before.block_count + 64);
    EXPECT_GE(peak.backing_bytes, peak.total.allocated_bytes);
    std::cout << "Heap blocks " << peak.block_count << " backing " << peak.backing_bytes << " allocated " << peak.total.allocated_bytes
              << "\n";
    auto retained = buffers.front();
    buffers.pop_back();
    device.set_optional_growth_limit(0);
    auto const desc = buffer_description(4096, D3D12_RESOURCE_FLAG_NONE);
    auto       page = create_optional_resource(device, desc, D3D12_RESOURCE_STATE_COMMON, L"Reused stream", MemorySubsystem::MeshPages);
    ASSERT_TRUE(page);
    auto const reused = device.gpu_memory_snapshot();
    EXPECT_EQ(reused.backing_bytes, peak.backing_bytes);
    EXPECT_EQ(reused.admission.charged_bytes, 0U);
    EXPECT_EQ(reused.admission.reuses, peak.admission.reuses + 1);
    EXPECT_EQ(reused.admission.denials, peak.admission.denials);
    page.Reset();
    // A logical request larger than any pool block must grow. A subsequent
    // request can reuse the released page even after exhausting the group cap.
    auto const large = buffer_description(20ULL << 20, D3D12_RESOURCE_FLAG_NONE);
    auto       remaining = device.native().GetResourceAllocationInfo(0, 1, &large).SizeInBytes;
    device.set_optional_growth_limit(remaining);
    auto grouped = [&](D3D12_RESOURCE_DESC const& preferred, D3D12_RESOURCE_DESC const* reduced = nullptr) {
        return create_optional_resource(device, preferred, D3D12_RESOURCE_STATE_COMMON, L"Bounded stream", MemorySubsystem::MeshPages,
                                        reduced, nullptr, &remaining);
    };
    auto grown = grouped(large);
    ASSERT_TRUE(grown);
    EXPECT_EQ(remaining, 0U);
    EXPECT_FALSE(grouped(large));
    auto fallback = grouped(large, &desc);
    ASSERT_TRUE(fallback);
    EXPECT_EQ(fallback->GetDesc().Width, desc.Width);
    EXPECT_EQ(device.gpu_memory_snapshot().admission.charged_bytes, 0U);
    EXPECT_EQ(remaining, 0U);
    grown.Reset();
    fallback.Reset();
    buffers.clear();
    EXPECT_EQ(device.gpu_memory_snapshot().total.live_allocations, before.total.live_allocations + 1);
    retained.Reset();
    EXPECT_EQ(device.gpu_memory_snapshot().total.live_allocations, before.total.live_allocations);
}
