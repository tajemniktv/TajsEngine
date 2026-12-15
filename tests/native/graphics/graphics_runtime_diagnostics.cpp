#include "tests/support/graphics.h"
#include "engine/renderer/diagnostics/gpu_detail.h"
#include "tests/support/render_fixture.h"
#include "engine/graphics/diagnostics/gpu_markers.h"
#include "engine/graphics/diagnostics/resource_events.h"
#include "engine/graphics/resources/resource.h"
#include "engine/graphics/shaders/bytecode.h"
#include "engine/platform/diagnostics/clock.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <future>
#include <iomanip>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string_view>
#include <thread>
#include <type_traits>

namespace {
using namespace tajs;
using Microsoft::WRL::ComPtr;
using Frame = renderer::CompletedRenderFrame;
using graphics::Device;
using diagnostics::Status;
constexpr unsigned width = 24, height = 16;

using tajs::test::require;

class OptionsScope {
public:
    OptionsScope() : saved_(graphics::graphics_diagnostics_options()) {}
    ~OptionsScope() { graphics::configure_graphics_diagnostics(saved_); }

private:
    graphics::GraphicsDiagnosticsOptions saved_;
};

class Gate {
public:
    explicit Gate(Device& device) {
        graphics::check(device.native().CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence_)), "Create diagnostic queue gate");
        device.enqueue_wait(*fence_.Get(), 1);
    }
    ~Gate() { release(); }
    void release() noexcept { static_cast<void>(fence_->Signal(1)); }

private:
    ComPtr<ID3D12Fence> fence_;
};

template <typename Ready> void collect_until(Device& device, Ready ready) {
    auto const deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    for (;;) {
        device.collect_diagnostics();
        if (ready())
            return;
        if (std::chrono::steady_clock::now() >= deadline)
            throw std::runtime_error("GPU diagnostics did not complete without another scene submission");
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
}

scene::RenderWorldSnapshot fixture() {
    auto world = test::world();
    world.camera.position = {0, 0, -4};
    world.camera.vertical_fov_degrees = 35;
    world.sections.push_back(test::section(1));
    world.sections.front().material.base_color = {.7F, .4F, .2F};
    world.lights.front().properties.direction = {-.5F, .7F, -1.F};
    // The optical case has an unbounded absorbing camera medium, which
    // correctly extinguishes a directional light at infinity. A finite source
    // keeps both transport variants nonblack without changing that contract.
    scene::EvaluatedLight light;
    light.entity = 2;
    light.kind = scene::LightKind::Point;
    light.position = {-1, 1, -2};
    light.properties.color = {1, 1, 1};
    light.properties.intensity = 10;
    light.properties.range = 0;
    light.properties.shadows = true;
    world.lights.push_back(light);
    return world;
}

renderer::FrameOptions path_options(scene::DescriptorBinding binding) {
    renderer::FrameOptions options;
    options.output = renderer::Output::PathReference;
    options.reference_samples = 1;
    options.reference_samples_per_frame = 1;
    options.reference_bounces = 2;
    options.descriptor_binding = binding;
    return options;
}

void assert_completed(Frame const& frame, bool timestamps) {
    require(frame.status == Status::Valid && frame.submission.complete() && frame.submission_id != 0 && frame.recording_id != 0 &&
                frame.fence_value != 0 && frame.submission.submission_id == frame.submission_id &&
                frame.submission.recording_id == frame.recording_id && frame.submission.fence_value == frame.fence_value,
            "Completed frame lost its actual submission/fence identity");
    require(frame.record_end_ticks >= frame.record_begin_ticks && frame.completed_ns >= frame.record_end_ns,
            "Completed frame has invalid CPU recording/completion bounds");
    if (timestamps) {
        require(frame.gpu.status == Status::Valid && frame.gpu.frequency != 0 &&
                    frame.gpu.ticks.size() == static_cast<unsigned>(renderer::Stage::Count) + 1U,
                "Completed GPU timestamps are unavailable or have the wrong query count");
        for (std::size_t index = 0; index < frame.plan.passes.size(); ++index)
            if (frame.plan.passes[index].execute)
                require(frame.gpu.intervals[index] == Status::Valid && frame.timings.available[index] &&
                            std::isfinite(frame.timings.milliseconds[index]) && frame.timings.milliseconds[index] >= 0,
                        "An executed pass lacks a finite, nonnegative completed timestamp interval");
    } else {
        require(frame.gpu.status == Status::NotRecorded && frame.gpu.ticks.empty() &&
                    std::none_of(frame.timings.available.begin(), frame.timings.available.end(), [](bool value) { return value; }),
                "Disabled GPU timestamps became valid zero timings or retained an older frame's readback");
    }
}

void timestamp_contract(Device& device) {
    graphics::GpuTimestamps timestamps(device, 2);
    auto&                   commands = device.begin();
    bool                    rejected = false;
    try {
        timestamps.stamp(commands, 3);
    } catch (std::out_of_range const&) {
        rejected = true;
    }
    require(rejected, "Timestamp capacity must reject an out-of-range query before recording it");
    auto                 detail_timer = std::make_shared<graphics::GpuTimestamps>(device, 2 * renderer::GpuDetails::capacity - 1);
    renderer::GpuDetails details(detail_timer);
    details.stage = renderer::Stage::Culling;
    timestamps.stamp(commands, 0);
    {
        renderer::GpuDetailRecording bind(commands, &details);
        auto const                   root = renderer::gpu_detail(commands, "Parent");
        for (unsigned i = 0; i < renderer::GpuDetails::capacity; ++i) {
            auto const child = renderer::gpu_detail(commands, "Child");
        }
    }
    details.resolve(commands);
    timestamps.stamp(commands, 1);
    timestamps.stamp(commands, 2);
    timestamps.resolve(commands);
    device.submit(true);
    auto result = timestamps.read_result(device.last_submission_snapshot().calibration);
    require(result.status == Status::Valid && result.ticks.size() == 3 && result.intervals.size() == 2 &&
                std::all_of(result.intervals.begin(), result.intervals.end(), [](Status value) { return value == Status::Valid; }),
            "Adjacent native queries must support valid zero-duration intervals");
    Frame detailed;
    detailed.gpu = result;
    details.stage = renderer::Stage::Count;
    detailed.gpu.ticks.assign(renderer::stages.size() + 1, result.ticks.back());
    detailed.gpu.ticks[static_cast<unsigned>(renderer::Stage::Culling)] = result.ticks.front();
    details.publish(detailed);
    require(detailed.details_truncated && detailed.gpu_details.size() == renderer::GpuDetails::capacity &&
                detailed.gpu_details.front().valid && detailed.gpu_details.back().valid && detailed.gpu_details.back().parent == 0 &&
                detailed.gpu_details.back().milliseconds <= detailed.gpu_details.front().milliseconds,
            "Nested queries lost their parent when the detail buffer filled");
    timestamps.enabled(false);
    require(timestamps.read_result().status == Status::NotRecorded, "Disabled timestamp readback must stay unrecorded");
    rejected = false;
    try {
        graphics::GpuTimestamps invalid(device, std::numeric_limits<unsigned>::max());
    } catch (std::invalid_argument const&) {
        rejected = true;
    }
    require(rejected, "Timestamp query-count overflow must be rejected before creating a heap");
}

void submission_contract(Device& device) {
    std::vector<graphics::SubmissionSnapshot> completed;
    graphics::CommandQueue                    queue(device.native());
    queue.begin();
    queue.observe_recording([&](auto const& frame) { completed.push_back(frame); });
    queue.cancel_recording();
    require(completed.size() == 1 && completed.back().phase == graphics::SubmissionPhase::Canceled && completed.back().submission_id == 0,
            "Canceled native recording was submitted or never published");
    queue.begin();
    queue.observe_recording([&](auto const& frame) { completed.push_back(frame); });
    queue.execute();
    auto const submitted = queue.last_submission_snapshot();
    require(submitted.executed() && submitted.fence_value == 0, "Execution must precede its completion fence");
    // Controlled failure metadata after real native execution, not a forced
    // driver reset or a claim that DXGI Present itself failed in this fixture.
    queue.note_submission_error(graphics::SubmissionError::Presentation, E_FAIL);
    queue.wait_idle();
    require(completed.size() == 2 && completed.back().complete() && completed.back().error == graphics::SubmissionError::Presentation &&
                completed.back().fence_value != 0,
            "Executed-unfenced recovery lost completion or its post-execution error");
    queue.collect_diagnostics();
    require(completed.size() == 2, "A completion observer published the same native batch twice");
    auto records = diagnostics::recorder().snapshot();
    auto terminal = std::find_if(records.events.begin(), records.events.end(), [&](auto const& event) {
        return std::string_view(event.label.data()) == "GPU.Submission.Terminal" && event.related_id == submitted.submission_id;
    });
    auto mapping = std::find_if(records.events.begin(), records.events.end(), [&](auto const& event) {
        return std::string_view(event.label.data()) == "GPU.Submission.Fenced" && event.related_id == submitted.submission_id;
    });
    require(terminal != records.events.end() && terminal->status == Status::Error &&
                std::string_view(terminal->detail.data()).starts_with("phase=completed;") && mapping != records.events.end() &&
                mapping->payload[0] == submitted.queue_id && mapping->payload[1] != 0 &&
                mapping->payload[2] == completed.back().fence_value && mapping->payload[3] == submitted.recording_id,
            "Submission terminal status or fence-to-submission mapping was not persisted correctly");
}

void resource_switch(Device& device) {
    OptionsScope restore;
    auto         options = graphics::graphics_diagnostics_options();
    options.resource_events = true;
    graphics::configure_graphics_diagnostics(options);
    auto       resource = graphics::create_buffer(device.native(), 256, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ,
                                                  L"Resource event toggle fixture");
    auto const id = graphics::resource_diagnostics_id(*resource.Get());
    require(id != 0, "Enabled resource diagnostics did not assign an identity");
    auto const before = diagnostics::recorder().snapshot().event_cursor;
    options.resource_events = false;
    graphics::configure_graphics_diagnostics(options);
    ID3D12Resource* retiring[]{resource.Get()};
    device.defer_release(retiring);
    resource.Reset();
    auto records = diagnostics::recorder().snapshot(before);
    require(std::none_of(records.events.begin(), records.events.end(),
                         [&](auto const& event) { return event.kind == diagnostics::EventKind::Resource && event.related_id == id; }),
            "Disabled resource events still emitted retirement/final-release records");
}

void resource_retirement_completion(Device& device) {
    OptionsScope restore;
    auto         options = graphics::graphics_diagnostics_options();
    options.resource_events = true;
    graphics::configure_graphics_diagnostics(options);
    for (bool during_recording : {true, false}) {
        auto const cursor = diagnostics::recorder().snapshot().event_cursor;
        auto       resource = graphics::create_buffer(device.native(), 256, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ,
                                                      L"Retirement completion fixture");
        auto const id = graphics::resource_diagnostics_id(*resource.Get());
        Gate       gate(device);
        device.begin();
        ID3D12Resource* retiring[]{resource.Get()};
        if (during_recording)
            device.defer_release(retiring);
        device.submit(false);
        auto const submitted = device.last_submission_snapshot();
        if (!during_recording)
            device.defer_release(retiring);
        gate.release();
        device.wait_idle();
        auto records = diagnostics::recorder().snapshot(cursor);
        auto retirement = std::find_if(records.events.begin(), records.events.end(), [&](auto const& event) {
            return std::string_view(event.label.data()) == "GPU.Resource.Retire" && event.related_id == id;
        });
        auto terminal = std::find_if(records.events.begin(), records.events.end(), [&](auto const& event) {
            return std::string_view(event.label.data()) == "GPU.Submission.Terminal" && event.related_id == submitted.submission_id;
        });
        require(retirement != records.events.end() && terminal != records.events.end() && terminal->status == Status::Valid &&
                    std::string_view(terminal->detail.data()).starts_with("phase=completed;") &&
                    retirement->payload[1] == terminal->payload[0] &&
                    (during_recording ? retirement->parent_id == terminal->payload[1] : retirement->payload[0] == terminal->payload[2]),
                "Resource retirement cannot join its observed queue completion");
        require(std::none_of(records.events.begin(), records.events.end(),
                             [&](auto const& event) {
                                 return std::string_view(event.label.data()) == "GPU.Resource.FinalRelease" && event.related_id == id;
                             }),
                "An external COM owner did not keep final release distinct from GPU completion");
        auto const completed_cursor = records.event_cursor;
        resource.Reset();
        records = diagnostics::recorder().snapshot(completed_cursor);
        require(std::any_of(records.events.begin(), records.events.end(),
                            [&](auto const& event) {
                                return std::string_view(event.label.data()) == "GPU.Resource.FinalRelease" && event.related_id == id;
                            }),
                "Final native destruction was not recorded after queue completion");
    }
}

void immutable_completion(Device& device, std::filesystem::path const& assets) {
    auto world = fixture();
    auto viewer = std::make_unique<renderer::Renderer>(device, assets);
    viewer->resize(width, height);
    test::publish(*viewer, world, true);
    auto options = path_options(scene::DescriptorBinding::Automatic);
    viewer->draw(world.camera, options);
    auto const warm = viewer->latest_completed_frame();
    require(warm != nullptr, "Synchronous warm frame did not publish completion");
    Gate                         gate(device);
    std::array<std::uint64_t, 3> ids{};
    for (unsigned index = 0; index < ids.size(); ++index) {
        auto camera = world.camera;
        camera.position.x = static_cast<float>(index) * .1F;
        options.reference_bounces = 3 + index;
        viewer->set_diagnostic_context(
            {.view_id = 71, .host_id = 72, .update_id = 100 + index, .project_generation = 73, .settings_revision = 200 + index});
        viewer->draw(camera, options, renderer::FrameExecution::Queued);
        ids[index] = viewer->last_recorded_frame_id();
    }
    require(viewer->diagnostics_history(warm->frame_id).empty() && viewer->path_samples() == 1,
            "Blocked GPU work published completed data, or final CPU accumulation did not settle");
    require(device.try_begin_frame() == nullptr, "Blocked native submissions did not retain all three query slots");
    auto const wake = device.frame_slot_event();
    auto const last = device.last_submission();
    require(wake && device.frame_slot_event() == wake && device.submission_event(last) == wake &&
                WaitForSingleObject(wake, 0) == WAIT_TIMEOUT,
            "Blocked slots must expose a stable, unsignaled readiness handle");
    viewer->set_diagnostic_context({.view_id = 999, .settings_revision = 999});
    gate.release();
    require(WaitForSingleObject(wake, 30000) == WAIT_OBJECT_0 && !device.frame_slot_event(),
            "Queue retirement did not wake the owner of the next recording slot");
    collect_until(device, [&] { return viewer->diagnostics_history(warm->frame_id).size() == ids.size(); });
    require(!device.submission_event(last), "Retired submissions should not request another wait");
    auto frames = viewer->diagnostics_history(warm->frame_id);
    auto native = diagnostics::recorder().snapshot();
    for (unsigned index = 0; index < frames.size(); ++index) {
        auto const& frame = *frames[index];
        assert_completed(frame, true);
        require(frame.frame_id == ids[index] && frame.context.view_id == 71 && frame.context.host_id == 72 &&
                    frame.context.settings_revision == 200 + index && frame.context.update_id == 100 + index &&
                    frame.plan.requested.reference_bounces == 3 + index && frame.path_samples_generated == 1 &&
                    frame.path_samples_total == 1 && frame.camera.position.x == static_cast<float>(index) * .1F,
                "Delayed GPU completion was attached to newer view/camera/settings/sample state");
        auto summary =
            std::find_if(native.frames.begin(), native.frames.end(), [&](auto const& value) { return value.id == frame.frame_id; });
        require(summary != native.frames.end() && summary->settings_revision == frame.context.settings_revision &&
                    summary->render_settings_identity == frame.render_settings_identity && summary->render_settings_identity != 0,
                "Native frame summary conflates the host revision with its effective render settings identity");
    }
    auto const frozen = frames.front();
    auto const frozen_ticks = frozen->gpu.ticks;
    auto       diagnostics_options = graphics::graphics_diagnostics_options();
    diagnostics_options.detailed_gpu = true;
    diagnostics_options.gpu_timestamps = false;
    diagnostics_options.gpu_markers = false;
    graphics::configure_graphics_diagnostics(diagnostics_options);
    viewer->draw(world.camera, options);
    assert_completed(*viewer->latest_completed_frame(), false);
    require(!viewer->latest_completed_frame()->detailed_gpu && viewer->latest_completed_frame()->gpu_details.empty(),
            "Disabled stage queries recorded nested intervals");
    require(frozen->gpu.ticks == frozen_ticks && frozen->context.settings_revision == 200,
            "Query-slot reuse mutated an immutable completed frame");
    auto& commands = device.begin();
    require(!graphics::begin_gpu_event(commands, "Diagnostics.DisabledMarker", 1), "Disabled native markers still began an event");
    diagnostics_options.gpu_markers = true;
    graphics::configure_graphics_diagnostics(diagnostics_options);
    bool const marker = graphics::begin_gpu_event(commands, "Diagnostics.EnabledMarker", 2);
    require(marker == graphics::pix_markers_compiled(), "Marker effective state disagrees with optional PIX availability");
    if (marker)
        graphics::end_gpu_event(commands);
    device.submit(true);
    diagnostics_options.gpu_timestamps = true;
    graphics::configure_graphics_diagnostics(diagnostics_options);
    viewer->draw(world.camera, options);
    assert_completed(*viewer->latest_completed_frame(), true);
    auto const nested = viewer->latest_completed_frame();
    require(nested->detailed_gpu && !nested->gpu_details.empty() && !nested->details_truncated, "Detailed GPU intervals were not recorded");
    for (auto const& d : nested->gpu_details)
        require(d.valid && d.milliseconds >= 0 && d.milliseconds <= nested->timings.stage(d.stage) + 1e-6,
                "Nested interval outside its stage");
    diagnostics_options.detailed_gpu = false;
    graphics::configure_graphics_diagnostics(diagnostics_options);
    auto const                      before_close = viewer->latest_completed_frame()->completion_sequence;
    diagnostics::PublicationTracker preview(812);
    preview.queue(3);
    preview.finish(3, true);
    auto const accepted = preview.active();
    viewer->set_diagnostic_context({.view_id = accepted.view_id, .publication = accepted});
    Gate closing_gate(device);
    auto closing_camera = world.camera;
    closing_camera.position.y += .25F;
    viewer->draw(closing_camera, options, renderer::FrameExecution::Queued);
    auto const closing_id = viewer->last_recorded_frame_id();
    preview.queue(4);
    preview.abandon();
    auto const         blocked = diagnostics::recorder().publication_failure();
    std::promise<void> entered;
    auto               entered_future = entered.get_future();
    std::jthread       close([owned = std::move(viewer), &entered]() mutable {
        entered.set_value();
        owned.reset();
    });
    entered_future.wait();
    closing_gate.release();
    close.join();
    auto const final_record = diagnostics::recorder().publication_failure();
    auto const pending = std::find_if(blocked.pending.begin(), blocked.pending.end(),
                                      [&](auto const& op) { return op.frame_id == closing_id && op.key == accepted; });
    require(pending != blocked.pending.end() && pending->submission_id && pending->fence_value &&
                pending->gpu_status == Status::NotRecorded && pending->sample_end == pending->sample_begin + 1,
            "Abandoned view lost its pending GPU request or reported premature timing");
    require(final_record.last_completed.key == accepted && final_record.last_completed.frame_id == closing_id &&
                final_record.last_completed.submission_id == pending->submission_id &&
                final_record.last_completed.fence_value == pending->fence_value && final_record.last_completed.gpu_status == Status::Valid,
            "Abandoned view retired under the wrong publication or submission");
    auto closed = renderer::completed_diagnostics_history(before_close);
    require(std::any_of(closed.begin(), closed.end(),
                        [&](auto const& frame) { return frame->frame_id == closing_id && frame->status == Status::Valid; }),
            "Closing a view lost its final immutable completed packet");
    std::cout << "immutable_completion=pass final_settled=pass query_toggle=pass marker_compiled=" << marker << '\n';
}

void ray_equivalence(Device& device, std::filesystem::path const& assets, scene::DescriptorBinding binding, bool optical) {
    OptionsScope restore;
    auto         diagnostics_options = graphics::graphics_diagnostics_options();
    diagnostics_options.ray_counters = false;
    graphics::configure_graphics_diagnostics(diagnostics_options);
    auto world = fixture();
    if (optical)
        world.camera.medium_absorption = {.02F, .04F, .08F};
    auto const requested_binding = binding == scene::DescriptorBinding::Bounded ? "bounded" : "automatic";
    auto const transport = optical ? "optical_media" : "opaque_vacuum";
    std::cout << "ray_case_begin binding=" << requested_binding << " transport=" << transport << " extent=" << width << 'x' << height
              << " samples=4 bounces=2 finite_point_lights="
              << std::ranges::count(world.lights, scene::LightKind::Point, &scene::EvaluatedLight::kind) << std::endl;
    renderer::Renderer viewer(device, assets, {}, binding);
    viewer.resize(width, height);
    test::publish(viewer, world, true);
    auto options = path_options(binding);
    options.reference_samples = 4;
    options.reference_samples_per_frame = 4;
    viewer.draw(world.camera, options);
    auto baseline_frame = viewer.latest_completed_frame();
    auto baseline = viewer.capture_linear(options.output);
    require(baseline_frame && !baseline_frame->ray_counters.instrumented && baseline_frame->plan.complex_path_transport == optical,
            "Baseline did not select the expected opaque/optical uninstrumented transport");
    diagnostics_options.ray_counters = true;
    graphics::configure_graphics_diagnostics(diagnostics_options);
    viewer.reset_surface_history();
    viewer.draw(world.camera, options);
    auto instrumented_frame = viewer.latest_completed_frame();
    auto instrumented = viewer.capture_linear(options.output);
    assert_completed(*instrumented_frame, true);
    auto const& counters = instrumented_frame->ray_counters;
    require(counters.requested && counters.instrumented && counters.status == Status::Valid && !counters.overflow &&
                counters.values[0] != 0 && counters.values[2] != 0 && counters.values[3] != 0 &&
                counters.values[8] == width * height * 4U && counters.values.back() == 0 &&
                instrumented_frame->shader_variant.find("Counters") != std::string::npos &&
                baseline_frame->render_settings_identity != instrumented_frame->render_settings_identity,
            "Software ray counters were absent, overflowed, miscounted pixel samples, or masqueraded as a baseline");
    require(baseline.pixels.size() == instrumented.pixels.size(), "Ray instrumentation changed output dimensions");
    double      maximum_difference = 0;
    double      baseline_rgb_sum = 0, instrumented_rgb_sum = 0;
    float       baseline_rgb_max = 0, instrumented_rgb_max = 0;
    std::size_t baseline_nonzero_rgb = 0, instrumented_nonzero_rgb = 0;
    std::size_t maximum_difference_component = 0;
    for (std::size_t index = 0; index < baseline.pixels.size(); ++index) {
        require(std::isfinite(baseline.pixels[index]) && std::isfinite(instrumented.pixels[index]),
                "Ray fixture produced nonfinite output");
        double const difference = std::abs(static_cast<double>(baseline.pixels[index]) - instrumented.pixels[index]);
        if (difference > maximum_difference) {
            maximum_difference = difference;
            maximum_difference_component = index;
        }
        if (index % 4 != 3) {
            baseline_rgb_sum += baseline.pixels[index];
            instrumented_rgb_sum += instrumented.pixels[index];
            baseline_rgb_max = std::max(baseline_rgb_max, baseline.pixels[index]);
            instrumented_rgb_max = std::max(instrumented_rgb_max, instrumented.pixels[index]);
            baseline_nonzero_rgb += baseline.pixels[index] > 0;
            instrumented_nonzero_rgb += instrumented.pixels[index] > 0;
        }
    }
    std::cout << "ray_case binding=" << requested_binding << " transport=" << transport
              << " baseline_variant=" << baseline_frame->shader_variant << " ray_variant=" << instrumented_frame->shader_variant
              << " maximum_linear_difference=" << maximum_difference << " difference_component=" << maximum_difference_component
              << " baseline_rgb_sum=" << baseline_rgb_sum << " instrumented_rgb_sum=" << instrumented_rgb_sum
              << " baseline_rgb_max=" << baseline_rgb_max << " instrumented_rgb_max=" << instrumented_rgb_max
              << " baseline_nonzero_rgb=" << baseline_nonzero_rgb << " instrumented_nonzero_rgb=" << instrumented_nonzero_rgb
              << " samples=" << counters.values[8] << " queries=" << counters.values[0] << std::endl;
    require(baseline_nonzero_rgb != 0 && instrumented_nonzero_rgb != 0 && maximum_difference == 0,
            "Instrumented and normal ray variants did not produce identical nonblack linear output");
}

void counter_overflow(Device& device, std::filesystem::path const& assets) {
    renderer::RayCounters counters(device);
    D3D12_ROOT_PARAMETER  parameters[]{
        {.ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV, .Descriptor = {.ShaderRegister = 0, .RegisterSpace = 3}},
        {.ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS, .Constants = {.ShaderRegister = 0, .Num32BitValues = 1}}};
    D3D12_ROOT_SIGNATURE_DESC description{.NumParameters = 2, .pParameters = parameters};
    ComPtr<ID3DBlob>          serialized, errors;
    graphics::check(D3D12SerializeRootSignature(&description, D3D_ROOT_SIGNATURE_VERSION_1, &serialized, &errors),
                    "Serialize counter test root");
    ComPtr<ID3D12RootSignature> root;
    graphics::check(
        device.native().CreateRootSignature(0, serialized->GetBufferPointer(), serialized->GetBufferSize(), IID_PPV_ARGS(&root)),
        "Create counter test root");
    auto                              shader = graphics::load_shader(assets / "ValidateRayCounters.dxil");
    D3D12_COMPUTE_PIPELINE_STATE_DESC pipeline_description{.pRootSignature = root.Get(), .CS = {shader.data(), shader.size()}};
    ComPtr<ID3D12PipelineState>       pipeline;
    graphics::check(device.native().CreateComputePipelineState(&pipeline_description, IID_PPV_ARGS(&pipeline)),
                    "Create counter test pipeline");
    for (unsigned overflow : {1U, 0U}) {
        auto& commands = device.begin();
        counters.begin(commands);
        commands.SetComputeRootSignature(root.Get());
        commands.SetPipelineState(pipeline.Get());
        commands.SetComputeRootUnorderedAccessView(0, counters.address());
        commands.SetComputeRoot32BitConstant(1, overflow, 0);
        commands.Dispatch(1, 1, 1);
        counters.resolve(commands);
        device.submit(true);
        auto result = counters.read();
        require(result.overflow == (overflow != 0) && result.status == (overflow ? Status::Error : Status::Valid) &&
                    result.values[0] == (overflow ? 1U : 5U) && result.values[13] == 17U && result.values.back() == overflow,
                "Native counter overflow/reset/high-water/readback contract failed");
    }
}
} // namespace

TEST(GraphicsRuntimeDiagnosticsGpu, RecordingRetainsOwner) {
    if (tajs::test::execute_in_fresh_process())
        return;
    Device                 device(tajs::test::validation());
    graphics::CommandQueue queue(device.native());
    auto                   owner = std::make_shared<int>(17);
    std::weak_ptr<int>     weak = owner;

    queue.begin();
    queue.retain_recording_owner(owner);
    queue.cancel_recording();
    EXPECT_EQ(owner.use_count(), 1);

    ComPtr<ID3D12Fence> dependency;
    graphics::check(device.native().CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&dependency)), "Create retirement test fence");
    graphics::check(queue.native().Wait(dependency.Get(), 1), "Hold retirement test submission");
    try {
        queue.begin();
        queue.retain_recording_owner(std::move(owner));
        queue.execute();
        queue.retire(false);
        queue.collect_diagnostics();
        EXPECT_FALSE(weak.expired());
    } catch (...) {
        static_cast<void>(dependency->Signal(1));
        throw;
    }
    graphics::check(dependency->Signal(1), "Release retirement test submission");
    queue.wait_idle();
    EXPECT_TRUE(weak.expired());
}

TEST(GraphicsRuntimeDiagnosticsGpu, Contracts) {
    if (tajs::test::execute_in_fresh_process())
        return;
    auto const validation = tajs::test::validation(graphics::ValidationMode::Api);
    static_cast<void>(platform::diagnostics::install_native_clock());
    diagnostics::Settings settings;
    settings.event_capacity = 65536;
    settings.frame_capacity = 4096;
    diagnostics::recorder().configure(settings);
    diagnostics::name_thread("Graphics diagnostics contract");
    std::cout << std::setprecision(std::numeric_limits<double>::max_digits10);
    static_assert(!std::is_copy_constructible_v<graphics::GpuStageEvents>);
    static_assert(!std::is_move_constructible_v<graphics::GpuStageEvents>);
    Device                      device(validation);
    std::filesystem::path const assets = tajs::test::shader_assets();
    timestamp_contract(device);
    submission_contract(device);
    resource_switch(device);
    resource_retirement_completion(device);
    immutable_completion(device, assets);
    for (auto binding : {scene::DescriptorBinding::Automatic, scene::DescriptorBinding::Bounded})
        for (bool optical : {false, true})
            ray_equivalence(device, assets, binding, optical);
    counter_overflow(device, assets);
    device.wait_idle();
    std::cout << "GPU diagnostics runtime contracts passed; adapter=hardware"
              << " api_validation=1 gpu_validation=" << (validation == graphics::ValidationMode::Gpu) << '\n';
}
