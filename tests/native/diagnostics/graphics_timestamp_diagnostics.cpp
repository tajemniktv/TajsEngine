#include "tests/support/environment.h"
#include "engine/graphics/diagnostics/timestamp_values.h"

#include <array>
#include <cmath>
#include <limits>
#include <stdexcept>

namespace {
void require(bool condition) {
    if (!condition)
        throw std::runtime_error("GPU timestamp diagnostic contract failed.");
}
}
TEST(DiagnosticsTimestamps, Contracts) {
    using namespace tajs;
    using graphics::decode_gpu_timestamps;
    using diagnostics::Status;
    std::array<std::uint64_t, 4>        ticks{100, 125, 125, 200};
    graphics::GpuClockCalibration const calibration{.queue_id = 31,
                                                    .gpu_ticks = 70,
                                                    .cpu_ticks = 900,
                                                    .gpu_frequency = 1000,
                                                    .cpu_frequency = 10'000'000,
                                                    .collection_begin_ns = 45,
                                                    .collection_end_ns = 48,
                                                    .valid = true};
    auto                                valid = decode_gpu_timestamps(ticks, 1000, calibration);
    require(valid.status == Status::Valid && valid.ticks.size() == 4 && valid.ticks[3] == 200);
    require(valid.intervals[1] == Status::Valid && valid.milliseconds[1] == 0.0);
    require(valid.milliseconds[0] == 25.0 && valid.milliseconds[2] == 75.0);
    require(valid.calibration.queue_id == 31 && valid.calibration.cpu_ticks == 900 && valid.calibration.collection_end_ns == 48);

    auto unsupported = decode_gpu_timestamps(ticks, 0);
    require(unsupported.status == Status::Unsupported && unsupported.intervals[0] == Status::Unsupported);
    ticks[2] = 124;
    auto backwards = decode_gpu_timestamps(ticks, 1000);
    require(backwards.status == Status::Error && backwards.intervals[1] == Status::Error && backwards.intervals[2] == Status::Valid);

    // Large absolute GPU ticks, including long idle, retain exact integer deltas.
    std::array<std::uint64_t, 2> large{std::numeric_limits<std::uint64_t>::max() - 9, std::numeric_limits<std::uint64_t>::max() - 1};
    auto                         long_idle = decode_gpu_timestamps(large, 4'000'000);
    require(long_idle.status == Status::Valid && std::abs(long_idle.milliseconds[0] - 0.002) < 1e-12);
    std::array<std::uint64_t, 1> incomplete{5};
    require(decode_gpu_timestamps(incomplete, 1000).status == Status::Error);
    require(decode_gpu_timestamps({}, 1000).status == Status::Error);
}
