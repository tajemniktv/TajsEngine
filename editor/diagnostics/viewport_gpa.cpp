#include "editor/diagnostics/viewport_gpa.h"

#include <windows.h>
#include <algorithm>
#include <filesystem>
#include <stdexcept>
#include <utility>

namespace tajs::editor {
namespace {
std::wstring environment_value(wchar_t const* name) {
    auto const size = GetEnvironmentVariableW(name, nullptr, 0);
    if (!size)
        return {};
    std::wstring value(size, L'\0');
    auto const   length = GetEnvironmentVariableW(name, value.data(), size);
    if (length >= size)
        throw std::runtime_error("GPU profiling environment changed during startup");
    value.resize(length);
    return value;
}
} // namespace

ViewportGpa::ViewportGpa() {
    try {
        auto const dll = environment_value(L"TAJS_VIEWPORT_GPA_DLL");
        auto const package = environment_value(L"TAJS_VIEWPORT_GPA_DRIVER_QUALIFIED");
        if (dll.empty()) {
            disable("Off · set TAJS_VIEWPORT_GPA_DLL and qualify the driver before launch");
            return;
        }
        if (!environment_value(L"TAJS_VIEWPORT_CAPTURE").empty()) {
            disable("Unavailable during external viewport capture");
            return;
        }
        if (package.empty() || package.size() > 64 || package.find_first_not_of(L"0123456789.") != std::wstring::npos ||
            std::ranges::count(package, L'.') < 2 || package.front() == L'.' || package.back() == L'.' || package.contains(L"..")) {
            disable("Set TAJS_VIEWPORT_GPA_DRIVER_QUALIFIED to the qualified driver package version");
            return;
        }
        package_.assign(package.begin(), package.end());
        counters_ = std::make_unique<graphics::GpuCounters>(std::filesystem::path(dll));
        phase_ = Phase::Idle;
        status_ = "GPA " + counters_->version() + " · user-qualified package " + package_;
    } catch (std::exception const& error) {
        disable(error.what());
    }
}

void ViewportGpa::disable(std::string reason) {
    requested_ = 0;
    status_ = std::move(reason);
    phase_ = Phase::Disabled;
}

std::string ViewportGpa::status() const {
    std::lock_guard lock(mutex_);
    return status_;
}

bool ViewportGpa::available() const {
    std::lock_guard lock(mutex_);
    return phase_ == Phase::Idle;
}

bool ViewportGpa::pending() const {
    std::lock_guard lock(mutex_);
    return phase_ != Phase::Idle && phase_ != Phase::Disabled;
}

std::uint64_t ViewportGpa::recording_id() const {
    std::lock_guard lock(mutex_);
    return phase_ == Phase::Waiting ? sample_.recording_id : 0;
}

bool ViewportGpa::instrumented(std::uint64_t id) const {
    if (!counters_)
        return false;
    std::lock_guard lock(mutex_);
    return std::ranges::find(instrumented_, id) != instrumented_.end();
}

void ViewportGpa::request(std::uint64_t view_id, std::string counter) {
    std::lock_guard lock(mutex_);
    if (phase_ != Phase::Idle)
        return;
    if (!view_id || counter.empty()) {
        status_ = "Select a scene viewport and a counter";
        return;
    }
    if (counter == "WaveOccupancyPct") {
        status_ = "WaveOccupancyPct requires streaming · discrete capture unavailable";
        return;
    }
    sample_ = {.view_id = view_id, .counter = std::move(counter), .unit = {}};
    status_ = "Waiting for next scene render";
    phase_ = Phase::Armed;
    deadline_ = std::chrono::steady_clock::now() + std::chrono::seconds(15);
    requested_ = view_id;
}

bool ViewportGpa::begin(std::uint64_t view_id, std::uint64_t recording_id, ID3D12Device& device, ID3D12GraphicsCommandList& list) {
    std::lock_guard lock(mutex_);
    if (phase_ != Phase::Armed || !requested(view_id))
        return false;
    requested_ = 0;
    // A fresh discrete context per explicit capture avoids reusing a completed
    // GPA session or keeping counters enabled during ordinary rendering.
    try {
        counters_->open(device);
        if (counters_->select(std::span<std::string const>(&sample_.counter, 1)) != 1)
            throw std::runtime_error("Counter requires replay or is unavailable for single-pass recording");
        counters_->begin();
    } catch (std::exception const& error) {
        counters_->close();
        status_ = sample_.counter + " unavailable · " + error.what();
        phase_ = Phase::Idle;
        return false;
    }
    sample_.recording_id = recording_id;
    instrumented_.push_back(recording_id);
    if (instrumented_.size() > 256)
        instrumented_.pop_front();
    try {
        counters_->begin_sample(list, 0);
        phase_ = Phase::Recording;
        status_ = "Recording level viewport";
        return true;
    } catch (std::exception const& error) {
        counters_->close();
        disable(error.what());
        return false;
    }
}

void ViewportGpa::end_sample() {
    std::lock_guard lock(mutex_);
    try {
        counters_->end_sample();
    } catch (std::exception const& error) {
        counters_->close();
        disable(error.what());
    }
}

void ViewportGpa::submitted(graphics::SubmissionSnapshot const& submission) {
    std::lock_guard lock(mutex_);
    if (phase_ != Phase::Recording)
        return;
    try {
        counters_->end();
        if (submission.recording_id != sample_.recording_id || !submission.executed() ||
            submission.error != graphics::SubmissionError::None)
            throw std::runtime_error("Viewport counter submission was not confirmed");
        phase_ = Phase::Waiting;
        deadline_ = std::chrono::steady_clock::now() + std::chrono::seconds(15);
        status_ = "Waiting for GPU counter result";
    } catch (std::exception const& error) {
        disable(error.what());
    }
}

std::optional<GpaReading> ViewportGpa::take() {
    if (!counters_)
        return {};
    std::lock_guard lock(mutex_);
    if (phase_ == Phase::Armed && std::chrono::steady_clock::now() >= deadline_) {
        requested_ = 0;
        phase_ = Phase::Idle;
        status_ = "No matching viewport rendered within 15 s";
    }
    if (phase_ != Phase::Waiting)
        return {};
    try {
        if (!counters_->ready()) {
            if (std::chrono::steady_clock::now() >= deadline_)
                disable("GPU counter timed out · session retained until shutdown");
            return {};
        }
        auto const values = counters_->values();
        if (values.size() != 1 || values.front().counter.name != sample_.counter)
            throw std::runtime_error("Unexpected GPU counter result");
        sample_.value = values.front().value;
        sample_.unit = values.front().counter.unit;
        counters_->close();
        status_ = "Single viewport sample · package " + package_;
        phase_ = Phase::Idle;
        return std::move(sample_);
    } catch (std::exception const& error) {
        disable(error.what());
        return {};
    }
}

void ViewportGpa::cancel() {
    std::lock_guard lock(mutex_);
    disable("Viewport recording canceled");
}

void ViewportGpa::close() {
    std::lock_guard lock(mutex_);
    if (counters_)
        counters_->close();
    disable("Viewport profiling closed");
}
} // namespace tajs::editor
