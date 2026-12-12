#pragma once

#include <DirectXMath.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <stdexcept>
#include <vector>

namespace tajs::audio {
inline constexpr std::size_t max_wave_bytes = 16U * 1024 * 1024;
struct Sound {
    std::uint32_t             sample_rate;
    std::vector<std::int16_t> pcm;
};

// Fully resident, little-endian mono PCM16. No references into the import buffer survive.
[[nodiscard]] Sound decode_wave(std::span<std::byte const> file);

enum class Bus { Effects, Ambience };
struct Source {
    // Metres in the listener's orthonormal frame. X points right, Z forward.
    DirectX::XMFLOAT3 relative{};
    float             gain = 1;
    bool              occluded = false;
};
[[nodiscard]] std::array<float, 2> stereo_gains(Source const& source);

using VoiceId = std::uint64_t;
class NoOutput : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

// A single owner thread controls the graph. The device mixes independently.
// Each voice retains its samples until stopped, completed or the graph is destroyed.
class Mixer {
public:
    Mixer();
    ~Mixer();
    Mixer(Mixer const&) = delete;
    Mixer& operator=(Mixer const&) = delete;

    void set_gain(Bus bus, float gain);
    [[nodiscard]] VoiceId play(Bus bus, Sound sound, Source const& source, bool loop = false);
    bool update(VoiceId id, Source const& source);
    bool stop(VoiceId id);
    [[nodiscard]] bool playing(VoiceId id);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace tajs::audio
