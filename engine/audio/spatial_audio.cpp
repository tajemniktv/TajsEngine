#include "engine/audio/spatial_audio.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <string_view>

namespace tajs::audio {
namespace {
template <typename T> T read(std::span<std::byte const> bytes, std::size_t offset) {
    static_assert(std::endian::native == std::endian::little);
    T value;
    std::memcpy(&value, bytes.data() + offset, sizeof(value));
    return value;
}

bool tag(std::span<std::byte const> bytes, std::size_t offset, std::string_view name) {
    return std::memcmp(bytes.data() + offset, name.data(), name.size()) == 0;
}
} // namespace

Sound decode_wave(std::span<std::byte const> file) {
    if (file.size() < 12 || file.size() > max_wave_bytes || !tag(file, 0, "RIFF") || !tag(file, 8, "WAVE") ||
        read<std::uint32_t>(file, 4) != file.size() - 8) {
        throw std::invalid_argument("Expected a complete RIFF/WAVE file of at most 16 MiB.");
    }
    Sound sound{};
    for (auto rest = file.subspan(12); !rest.empty();) {
        if (rest.size() < 8) {
            throw std::invalid_argument("Incomplete WAVE chunk header.");
        }
        std::size_t const size = read<std::uint32_t>(rest, 4);
        auto const        padded = size + (size & 1U);
        if (padded > rest.size() - 8) {
            throw std::invalid_argument("Incomplete WAVE chunk payload.");
        }
        auto const bytes = rest.subspan(8, size);
        if (tag(rest, 0, "fmt ")) {
            if (sound.sample_rate || (size != 16 && size != 18) || read<std::uint16_t>(bytes, 0) != 1 ||
                read<std::uint16_t>(bytes, 2) != 1 || read<std::uint16_t>(bytes, 12) != 2 || read<std::uint16_t>(bytes, 14) != 16 ||
                (size == 18 && read<std::uint16_t>(bytes, 16) != 0)) {
                throw std::invalid_argument("Expected one mono 16-bit PCM format.");
            }
            sound.sample_rate = read<std::uint32_t>(bytes, 4);
            if (sound.sample_rate < 8000 || sound.sample_rate > 96000 || read<std::uint32_t>(bytes, 8) != sound.sample_rate * 2) {
                throw std::invalid_argument("Expected 8–96 kHz PCM with matching byte rate.");
            }
        } else if (tag(rest, 0, "data")) {
            if (!sound.sample_rate || !size || (size & 1U) || !sound.pcm.empty()) {
                throw std::invalid_argument("Expected one complete WAVE data chunk after the format.");
            }
            sound.pcm.resize(size / 2);
            std::memcpy(sound.pcm.data(), bytes.data(), size);
        }
        rest = rest.subspan(8 + padded);
    }
    if (sound.pcm.empty()) {
        throw std::invalid_argument("WAVE has no samples.");
    }
    return sound;
}

std::array<float, 2> stereo_gains(Source const& source) {
    auto const [x, y, z] = source.relative;
    auto const distance = std::hypot(x, y, z);
    if (!std::isfinite(distance) || !(source.gain >= 0 && source.gain <= 1)) {
        throw std::invalid_argument("Audio needs finite coordinates and a gain between zero and one.");
    }
    // Smooth the direction across the centre to avoid a pan discontinuity when
    // the camera passes through a source. The near-field distance floor is 1 m.
    float const divisor = std::max(.1F, distance);
    float const pan = std::clamp(x / divisor, -1.F, 1.F);
    float const rear = 1.F + .5F * std::clamp(z / divisor, -1.F, 0.F);
    float const level = source.gain * rear * (source.occluded ? .25F : 1.F) / std::max(1.F, distance);
    return {level * std::sqrt(.5F * (1.F - pan)), level * std::sqrt(.5F * (1.F + pan))};
}
} // namespace tajs::audio
