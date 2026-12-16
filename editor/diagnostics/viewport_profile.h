#pragma once

#include "engine/renderer/diagnostics/completed_frame.h"
#include <chrono>
#include <deque>
#include <filesystem>
#include <future>
#include <map>
#include <memory>
#include <string>

namespace tajs::editor {
class ViewportGpa;
using ProfileFrame = std::shared_ptr<renderer::CompletedRenderFrame const>;
struct ProfileMetric {
    double      value{};
    std::string unit;
};
struct ViewportSample {
    ProfileFrame                         frame;
    std::string                          provider;
    std::map<std::string, ProfileMetric> metrics;
    std::uint64_t                        driver_frame = 0, samples = 0;
    double                               submission_ms = 0;
};
struct ProfileInterval {
    std::uint64_t  begin{}, end{};
    ViewportSample sample;
};
struct ProfileResult {
    std::string                  status, message;
    std::uint64_t                frequency{};
    std::vector<ProfileInterval> intervals;
};
ProfileResult read_profile_result(std::filesystem::path const& directory, std::uint64_t id, std::uint64_t view);
ViewportSample match_profile(ProfileResult const& result, std::deque<ProfileFrame> const& frames, std::uint64_t view);

class ViewportProfile {
public:
    ViewportProfile();
    [[nodiscard]] bool triggering() const { return pending() && rgp() && std::chrono::steady_clock::now() < trigger_until_; }
    void observe(ProfileFrame const& frame);
    void poll(std::shared_ptr<ViewportGpa> const& gpa);
    void request(ProfileFrame const& target, std::shared_ptr<ViewportGpa> const& gpa);
    [[nodiscard]] bool pending() const { return view_ != 0; }
    [[nodiscard]] bool rgp() const { return !directory_.empty(); }
    std::string    message;
    std::string    counter = "GPUBusy";
    ViewportSample latest, baseline;

private:
    std::filesystem::path                 directory_;
    std::uint64_t                         id_{}, view_{}, generation_{};
    std::chrono::steady_clock::time_point deadline_, trigger_until_;
    std::deque<ProfileFrame>              frames_;
    std::future<ProfileResult>            io_;
    std::optional<ProfileResult>          result_;
    void finish(std::string text);
};
} // namespace tajs::editor
