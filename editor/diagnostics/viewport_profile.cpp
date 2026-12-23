#include "editor/diagnostics/viewport_profile.h"
#include "editor/diagnostics/viewport_gpa.h"
#include "engine/core/document_json.h"
#include "engine/core/tasks.h"

#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <stdexcept>

namespace tajs::editor {
using document_json::Json;
using namespace std::chrono_literals;

ProfileResult read_profile_result(std::filesystem::path const& directory, std::uint64_t id, std::uint64_t view) {
    auto          file = directory / "result.json";
    std::ifstream input(file, std::ios::binary);
    if (!input)
        return {};
    if (std::filesystem::file_size(file) > 4 * 1024 * 1024)
        throw std::runtime_error("Oversized RGP summary");
    auto          data = Json::parse(input);
    ProfileResult result;
    result.status = data.at("status").get<std::string>();
    result.message = data.at("message").get<std::string>();
    if (result.status == "error" && data.at("id") == 0)
        return result;
    if (data.at("id") != id || data.at("view_id") != view)
        return {};
    if (result.status != "complete")
        return result;
    result.frequency = data.at("frequency").get<std::uint64_t>();
    document_json::require_array(data.at("submissions"));
    if (!result.frequency)
        throw std::runtime_error("Missing RGP clock");
    for (auto const& entry : data.at("submissions")) {
        ProfileInterval interval;
        interval.begin = entry.at("start_tick").get<std::uint64_t>();
        interval.end = entry.at("end_tick").get<std::uint64_t>();
        auto& sample = interval.sample;
        sample.provider = "RGP";
        sample.samples = entry.at("samples").get<std::uint64_t>();
        sample.driver_frame = entry.at("frame").get<std::uint64_t>();
        if (interval.end <= interval.begin || sample.samples < 4)
            continue;
        sample.submission_ms = 1000. * double(interval.end - interval.begin) / double(result.frequency);
        for (auto const* key : {"Instruction", "Scalar", "L0", "L1", "L2"}) {
            auto const& cache = entry.at("caches").at(key);
            auto const  requests = cache.at("requests").get<double>();
            auto const  hits = cache.at("hits").get<double>();
            auto const  misses = cache.at("misses").get<double>();
            if (hits < 0 || misses < 0 || hits + misses != requests)
                throw std::runtime_error("Invalid RGP cache counts");
            auto const name = std::string(key);
            if (requests > 0)
                sample.metrics[name + " hit rate"] = {100. * hits / requests, "%"};
            sample.metrics[name + " requests"] = {requests, "requests"};
            sample.metrics[name + " misses"] = {misses, "misses"};
        }
        result.intervals.push_back(std::move(interval));
    }
    return result;
}

ViewportSample match_profile(ProfileResult const& result, std::deque<ProfileFrame> const& frames, std::uint64_t view) {
    ViewportSample matched;
    for (auto const& frame : frames) {
        if (!frame || !view || frame->context.view_id != view || frame->gpu.frequency != result.frequency ||
            frame->submission_gpu_ms().value_or(0) <= 0)
            continue;
        for (auto const& interval : result.intervals) {
            if (interval.begin > frame->gpu.ticks.front() || interval.end < frame->gpu.ticks.back())
                continue;
            if (matched.frame)
                throw std::runtime_error("Multiple viewport intervals matched the trace. Capture again.");
            matched = interval.sample;
            matched.frame = frame;
        }
    }
    return matched;
}

ViewportProfile::ViewportProfile() {
    wchar_t*    root = nullptr;
    std::size_t length = 0;
    if (_wdupenv_s(&root, &length, L"TAJS_VIEWPORT_CAPTURE") == 0 && root) {
        std::filesystem::path path(root);
        std::free(root);
        if (path.is_absolute())
            directory_ = std::move(path);
    }
}
void ViewportProfile::observe(ProfileFrame const& frame) {
    if (!pending() || frame->context.view_id != view_ || generation_ != frame->context.project_generation)
        return;
    frames_.push_back(frame);
    if (frames_.size() > 512)
        frames_.pop_front();
}
void ViewportProfile::finish(std::string text) {
    message = std::move(text);
    view_ = 0;
    frames_.clear();
    result_.reset();
}
void ViewportProfile::request(ProfileFrame const& target, std::shared_ptr<ViewportGpa> const& gpa) {
    if (pending() || !target || !target->context.view_id)
        return;
    try {
        view_ = target->context.view_id;
        generation_ = target->context.project_generation;
        auto const now = std::chrono::steady_clock::now();
        deadline_ = now + 20s;
        trigger_until_ = now + 400ms;
        ++id_;
        message = "Waiting for live viewport submission";
        if (rgp()) {
            io_ = core::async(core::Priority::Background, [dir = directory_, view = view_, id = id_] {
                auto          temp = dir / "request.tmp";
                std::ofstream out;
                out.exceptions(std::ios::badbit | std::ios::failbit);
                out.open(temp, std::ios::binary);
                out << Json{{"id", id}, {"view_id", view}}.dump();
                out.close();
                std::filesystem::rename(temp, dir / "request.json");
                return ProfileResult{};
            });
        } else if (gpa && gpa->available())
            gpa->request(view_, counter);
        else
            finish("No hardware profiler connected");
    } catch (std::exception const& error) {
        finish(error.what());
    }
}
void ViewportProfile::poll(std::shared_ptr<ViewportGpa> const& gpa) {
    if (!pending()) {
        if (gpa && gpa->pending())
            (void)gpa->take();
        return;
    }
    try {
        if (io_.valid()) {
            if (io_.wait_for(0s) != std::future_status::ready)
                return;
            auto result = io_.get();
            if (result.status == "error") {
                finish(result.message);
                return;
            }
            if (result.status == "complete")
                result_ = std::move(result);
        }
        if (std::chrono::steady_clock::now() >= deadline_) {
            finish("No matching live viewport frame. Check timestamps and profiler connection.");
            return;
        }
        if (rgp()) {
            if (!result_) {
                io_ = core::async(core::Priority::Background,
                                  [dir = directory_, id = id_, view = view_] { return read_profile_result(dir, id, view); });
                return;
            }
            auto sample = match_profile(*result_, frames_, view_);
            if (!sample.frame) {
                if (result_->intervals.empty() ||
                    (!frames_.empty() && frames_.back()->gpu.ticks.size() &&
                     std::ranges::all_of(result_->intervals, [&](auto const& i) { return i.end < frames_.back()->gpu.ticks.front(); })))
                    finish("No unique sampled submission for this viewport. Capture again.");
                return;
            }
            latest = std::move(sample);
        } else if (gpa) {
            auto const id = gpa->recording_id();
            auto       match = std::ranges::find_if(frames_, [id](auto const& f) { return id && f->recording_id == id; });
            // Only consume the completed sample once its matching frame has retired.
            if (id && match == frames_.end())
                return;
            auto reading = gpa->take();
            if (!reading) {
                if (!gpa->pending())
                    finish(gpa->status());
                return;
            }
            if (match == frames_.end() || reading->view_id != view_ || reading->recording_id != id || !(*match)->submission_gpu_ms()) {
                finish("Counter recording did not match a completed viewport");
                return;
            }
            latest = {.frame = *match, .provider = "GPUPerfAPI", .metrics = {}};
            latest.metrics[reading->counter] = {reading->value, reading->unit};
            if (reading->counter == "LocalVidMemBytes") {
                auto const ms = latest.frame->submission_gpu_ms().value_or(0);
                if (ms > 0)
                    latest.metrics["Local bandwidth estimate"] = {reading->value / (ms * 1.e6), "GB/s"};
            }
        }
        finish("Captured live viewport");
    } catch (std::exception const& error) {
        finish(error.what());
    }
}
} // namespace tajs::editor
