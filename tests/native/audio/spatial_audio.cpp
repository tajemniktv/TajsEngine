#include "application/play_audio.h"
#include "engine/runtime/play_session.h"
#include "engine/audio/spatial_audio.h"
#include "tests/support/environment.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <fstream>
#include <iostream>
#include <limits>
#include <spanstream>
#include <thread>

namespace tajs::audio {
namespace {
auto wave() {
    // Include a padded metadata chunk. 16 kHz, three signed samples.
    return std::to_array<unsigned char>({'R', 'I', 'F', 'F', 52,  0,   0,   0,   'W', 'A', 'V', 'E', 'J', 'U', 'N', 'K', 1, 0, 0,   0,
                                         5,   0,   'f', 'm', 't', ' ', 16,  0,   0,   0,   1,   0,   1,   0,   128, 62,  0, 0, 0,   125,
                                         0,   0,   2,   0,   16,  0,   'd', 'a', 't', 'a', 6,   0,   0,   0,   0,   128, 0, 0, 255, 127});
}

TEST(AudioSpatial, ImportsOwnedMonoPcmAndRejectsBrokenChunks) {
    auto       file = wave();
    auto const bytes = std::as_bytes(std::span(file));
    auto const sound = decode_wave(bytes);
    EXPECT_EQ(sound.sample_rate, 16000U);
    EXPECT_EQ(sound.pcm, (std::vector<std::int16_t>{-32768, 0, 32767}));
    for (std::size_t n = 0; n < file.size(); ++n) {
        EXPECT_THROW(static_cast<void>(decode_wave(bytes.first(n))), std::invalid_argument);
    }
    file[32] = 2; // stereo
    EXPECT_THROW(static_cast<void>(decode_wave(bytes)), std::invalid_argument);
    file = wave();
    file[50] = 255; // oversized payload
    EXPECT_THROW(static_cast<void>(decode_wave(bytes)), std::invalid_argument);
    file.fill(0);
    EXPECT_EQ(sound.pcm.back(), 32767);
}

TEST(AudioSpatial, ReadsOnlyThePcmChunkAndChecksTrailingMetadata) {
    auto const                 file = wave();
    std::vector<unsigned char> bytes(file.begin(), file.end());
    bytes.insert(bytes.end(), {'J', 'U', 'N', 'K', 1, 0, 0, 0, 7, 0});
    bytes[4] += 10;
    std::ispanstream            input{std::span(reinterpret_cast<char const*>(bytes.data()), bytes.size())};
    WaveReader                  reader(input);
    std::array<std::int16_t, 2> buffer{};
    EXPECT_EQ(reader.read_samples({}), 0U);
    EXPECT_EQ(reader.read_samples(buffer), 2U);
    EXPECT_EQ(buffer[0], -32768);
    EXPECT_EQ(buffer[1], 0);
    buffer[1] = 123;
    EXPECT_EQ(reader.read_samples(buffer), 1U);
    EXPECT_EQ(buffer[0], 32767);
    EXPECT_EQ(buffer[1], 123);
    EXPECT_EQ(reader.read_samples(buffer), 0U);
    bytes[file.size() + 4] = 3; // Trailing chunk exceeds the declared file size.
    EXPECT_THROW(static_cast<void>(decode_wave(std::as_bytes(std::span(bytes)))), std::invalid_argument);
}

constexpr unsigned block_frames = 240, queue_depth = 3;
constexpr auto     period = std::chrono::milliseconds(5);
using Duration = std::chrono::nanoseconds;

// Replay one serial producer against a periodic consumer. A slot is reusable
// at dequeue. A missed callback emits silence and retries the same block next tick.
auto missed_callbacks(std::span<Duration const> refills) {
    std::array<Duration, queue_depth> available{};
    for (unsigned i = 0; i < queue_depth; ++i) {
        available[i] = i * period;
    }
    Duration     ready{}, deadline = queue_depth * period;
    std::int64_t misses = 0;
    for (std::size_t i = 0; i < refills.size(); ++i) {
        auto& slot = available[i % queue_depth];
        ready = std::max(slot, ready) + refills[i];
        if (ready > deadline) {
            auto const ticks = 1 + (ready - deadline - Duration{1}) / period;
            deadline += ticks * period;
            misses += ticks;
        }
        slot = deadline;
        deadline += period;
    }
    return misses;
}

TEST(AudioSpatial, SilentWaveStreamBudget) {
    using namespace std::chrono_literals;
    using Clock = std::chrono::steady_clock;
    constexpr unsigned rate = 48000, tail = 37, samples = 2 * rate + tail;
    constexpr unsigned blocks = samples / block_frames + 1;
    static_assert(rate * period.count() == 1000 * block_frames);
    test::TestDirectory directory;
    auto const          path = directory.path() / "square-wave.wav";
    {
        auto               header = wave();
        constexpr unsigned header_bytes = 54;
        auto const         put = [&](unsigned offset, std::uint32_t value) { std::memcpy(header.data() + offset, &value, sizeof(value)); };
        put(4, header_bytes + samples * 2 - 8);
        put(34, rate);
        put(38, rate * 2);
        put(50, samples * 2);
        std::ofstream output(path, std::ios::binary);
        output.write(reinterpret_cast<char const*>(header.data()), header_bytes);
        for (unsigned i = 0; i < samples; ++i) {
            std::int16_t const value = (i / block_frames) % 2 ? -16384 : 16384;
            output.write(reinterpret_cast<char const*>(&value), sizeof(value));
        }
        output.close();
        ASSERT_TRUE(output);
    }

    struct Block {
        std::array<float, block_frames> pcm;
        std::size_t                     count;
    };
    std::array<Block, queue_depth>         ring{};
    std::array<std::int16_t, block_frames> raw{};
    std::array<Duration, blocks>           reads{}, effects{}, service{};
    float                                  low_pass = 0;
    auto const                             start = Clock::now();
    std::ifstream                          input(path, std::ios::binary);
    WaveReader                             stream(input);
    auto const                             opened = Clock::now();
    auto const                             fill = [&](unsigned i) {
        auto&      block = ring[i % queue_depth];
        auto const begin = Clock::now();
        block.count = stream.read_samples(raw);
        auto const decoded = Clock::now();
        for (std::size_t n = 0; n < block.count; ++n) {
            // Stateful one-pole low-pass, y[n] = (x[n] + y[n-1]) / 2.
            low_pass = .5F * (static_cast<float>(raw[n]) / 32768.F + low_pass);
            block.pcm[n] = low_pass;
        }
        auto const end = Clock::now();
        reads[i] = decoded - begin;
        effects[i] = end - decoded;
        service[i] = end - begin;
    };
    for (unsigned i = 0; i < queue_depth; ++i) {
        fill(i);
    }
    auto const primed = Clock::now();
    ASSERT_EQ(stream.sample_rate(), rate);
    ASSERT_EQ(stream.remaining(), samples - queue_depth * block_frames);
    for (unsigned i = 0; i < blocks; ++i) {
        auto const& block = ring[i % queue_depth];
        ASSERT_EQ(block.count, i + 1 == blocks ? tail : block_frames);
        // A 240-sample plateau settles to exactly +/-0.5 in float. The next
        // sign reversal cancels it for one sample, even across ring wraps.
        float const plateau = i % 2 ? -.5F : .5F;
        EXPECT_FLOAT_EQ(block.pcm[0], i ? 0.F : .25F);
        EXPECT_FLOAT_EQ(block.pcm[1], i ? plateau * .5F : .375F);
        EXPECT_FLOAT_EQ(block.pcm[block.count - 1], plateau);
        if (i + queue_depth < blocks) {
            fill(i + queue_depth);
        }
    }
    EXPECT_EQ(stream.remaining(), 0U);
    EXPECT_EQ(stream.read_samples(raw), 0U);
    // Exactly on deadline succeeds. A 25 ms refill misses 15 and 20 ms,
    // then recovers at 25 ms without losing or reordering content.
    std::array<Duration, 8> stalled{15ms};
    EXPECT_EQ(missed_callbacks(stalled), 0);
    stalled[0] = 25ms;
    EXPECT_EQ(missed_callbacks(stalled), 2);
    auto const p95 = [](auto durations) {
        std::ranges::sort(durations);
        return durations[durations.size() * 95 / 100].count();
    };
    std::cout << "Silent 48 kHz mono PCM16, " << blocks << " blocks, 5 ms period, 15 ms queued. Warm-file open/scan "
              << Duration(opened - start).count() << " ns, open through prefill " << Duration(primed - start).count()
              << " ns. Per-block p95 ns read/convert+low-pass/combined " << p95(reads) << "/" << p95(effects) << "/" << p95(service)
              << ", worst combined ns " << std::ranges::max(service).count() << ", simulated missed callbacks (measured costs) "
              << missed_callbacks(std::span(service).subspan(queue_depth)) << ", synthetic 25 ms stall " << missed_callbacks(stalled)
              << ".\n";
}

TEST(AudioSpatial, PublishedListenerFollowsCameraWithoutASecondSceneExtraction) {
    runtime::PlaySession play(scene::SceneDocument{}, {});
    auto const           before = play.publish();
    auto                 camera = before.camera;
    camera.position.x = 4;
    play.set_preview_camera(camera);
    auto const after = play.publish();
    ASSERT_EQ(before.version.scene, after.version.scene);
    auto const source = DirectX::XMFLOAT3{2, 0, 1};
    EXPECT_FLOAT_EQ(application::audition_source(before, source).relative.x, 2.F);
    EXPECT_FLOAT_EQ(application::audition_source(after, source).relative.x, -2.F);
    play.set_observer_camera(scene::Camera{.position = {-100, 0, 0}});
    auto const observer = play.publish();
    EXPECT_FLOAT_EQ(observer.camera.position.x, -100.F);
    EXPECT_FLOAT_EQ(application::audition_source(observer, source).relative.x, -2.F);
}

TEST(AudioSpatial, CameraOwnsListenerAndOnlyInterveningOpaqueBoundsOcclude) {
    scene::RenderWorldSnapshot world;
    auto       levels = [&](DirectX::XMFLOAT3 position) { return stereo_gains(application::audition_source(world, position)); };
    auto const front = levels({0, 0, 1});
    EXPECT_FLOAT_EQ(front[0], front[1]);
    EXPECT_NEAR(front[0] * front[0] + front[1] * front[1], 1.F, 1.e-6F);
    EXPECT_FLOAT_EQ(levels({0, 0, 4})[0], front[0] / 4);
    EXPECT_FLOAT_EQ(levels({0, 0, -1})[1], front[1] / 2);
    EXPECT_FLOAT_EQ(levels({-1, 0, 0})[1], 0);
    EXPECT_FLOAT_EQ(levels({1, 0, 0})[0], 0);
    world.camera.position = {2, 0, 0};
    world.camera.yaw = DirectX::XM_PIDIV2;
    EXPECT_NEAR(levels({3, 0, 0})[0], front[0], 1.e-5F);
    EXPECT_GT(levels({2, 0, 1})[0], levels({2, 0, 1})[1]);
    auto& wall = world.sections.emplace_back();
    wall.bounds = {{3, -1, -1}, {4, 1, 1}};
    EXPECT_NEAR(levels({6, 0, 0})[0], front[0] / 16, 1.e-5F);
    EXPECT_NEAR(levels({3.5F, 0, 0})[0], front[0] / 1.5F, 1.e-5F);
    wall.material.transmission = 1;
    EXPECT_NEAR(levels({6, 0, 0})[0], front[0] / 4, 1.e-5F);
    EXPECT_THROW(static_cast<void>(stereo_gains({.gain = std::numeric_limits<float>::quiet_NaN()})), std::invalid_argument);
}

TEST(AudioSpatial, TwoMutedBusesRetireFinishedAndStoppedVoices) {
    using namespace std::chrono_literals;
    try {
        Mixer mixer;
        mixer.set_gain(Bus::Effects, 0);
        mixer.set_gain(Bus::Ambience, 0);
        EXPECT_THROW(mixer.set_gain(Bus::Ambience, 2), std::invalid_argument);
        auto const make_sound = [] { return Sound{48000, std::vector<std::int16_t>(4800)}; };
        auto const continuous = mixer.play(Bus::Ambience, make_sound(), {}, true);
        auto const once = mixer.play(Bus::Effects, make_sound(), {});
        EXPECT_NE(continuous, once);
        EXPECT_TRUE(mixer.update(continuous, {{1, 2, 3}, .5F, true}));
        auto const limit = std::chrono::steady_clock::now() + 2s;
        while (mixer.playing(once) && std::chrono::steady_clock::now() < limit) {
            std::this_thread::sleep_for(10ms);
        }
        EXPECT_FALSE(mixer.playing(once));
        EXPECT_FALSE(mixer.update(once, {}));
        EXPECT_TRUE(mixer.playing(continuous));
        EXPECT_TRUE(mixer.stop(continuous));
        EXPECT_FALSE(mixer.stop(continuous));
        EXPECT_FALSE(mixer.playing(continuous));
        // Destruction while a voice is still queued must release the device
        // before any samples can be accessed again.
        EXPECT_TRUE(mixer.playing(mixer.play(Bus::Ambience, make_sound(), {}, true)));
    } catch (NoOutput const& e) {
        GTEST_SKIP() << e.what();
    }
}
} // namespace
} // namespace tajs::audio
