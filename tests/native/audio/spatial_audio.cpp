#include "application/play_audio.h"
#include "engine/audio/spatial_audio.h"
#include "tests/support/environment.h"

#include <array>
#include <chrono>
#include <cmath>
#include <limits>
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
