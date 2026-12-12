#include "engine/audio/spatial_audio.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <spanstream>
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

WaveReader::WaveReader(std::istream& input) : input_(input) {
    std::streamoff const length = input_.seekg(0, std::ios::end).tellg();
    if (length < 12 || length > static_cast<std::streamoff>(max_wave_bytes)) {
        throw std::invalid_argument("Expected a complete RIFF/WAVE file of at most 16 MiB.");
    }
    auto const                file_size = static_cast<std::size_t>(length);
    std::array<std::byte, 18> header{};
    auto const                read_header = [&](std::size_t count) {
        if (!input_.read(reinterpret_cast<char*>(header.data()), static_cast<std::streamsize>(count))) {
            throw std::invalid_argument("Incomplete WAVE header.");
        }
    };
    input_.seekg(0);
    read_header(12);
    if (!tag(header, 0, "RIFF") || !tag(header, 8, "WAVE") || read<std::uint32_t>(header, 4) != file_size - 8) {
        throw std::invalid_argument("Expected a complete RIFF/WAVE file.");
    }
    // Scan through trailing metadata too, before exposing any sample data.
    std::size_t data_offset = 0;
    for (std::size_t offset = 12; offset < file_size;) {
        if (file_size - offset < 8) {
            throw std::invalid_argument("Incomplete WAVE chunk header.");
        }
        read_header(8);
        offset += 8;
        std::size_t const size = read<std::uint32_t>(header, 4);
        auto const        padded = size + (size & 1U);
        if (padded > file_size - offset) {
            throw std::invalid_argument("Incomplete WAVE chunk payload.");
        }
        if (tag(header, 0, "fmt ")) {
            if (sample_rate_ || (size != 16 && size != 18)) {
                throw std::invalid_argument("Expected one mono 16-bit PCM format.");
            }
            read_header(size);
            if (read<std::uint16_t>(header, 0) != 1 || read<std::uint16_t>(header, 2) != 1 || read<std::uint16_t>(header, 12) != 2 ||
                read<std::uint16_t>(header, 14) != 16 || (size == 18 && read<std::uint16_t>(header, 16) != 0)) {
                throw std::invalid_argument("Expected one mono 16-bit PCM format.");
            }
            sample_rate_ = read<std::uint32_t>(header, 4);
            if (sample_rate_ < 8000 || sample_rate_ > 96000 || read<std::uint32_t>(header, 8) != sample_rate_ * 2) {
                throw std::invalid_argument("Expected 8–96 kHz PCM with matching byte rate.");
            }
        } else {
            if (tag(header, 0, "data")) {
                if (!sample_rate_ || !size || (size & 1U) || data_offset) {
                    throw std::invalid_argument("Expected one complete WAVE data chunk after the format.");
                }
                data_offset = offset;
                remaining_ = size / sizeof(std::int16_t);
            }
            if (padded && !input_.seekg(static_cast<std::streamoff>(padded), std::ios::cur)) {
                throw std::invalid_argument("Cannot skip WAVE chunk.");
            }
        }
        offset += padded;
    }
    if (!data_offset || !input_.seekg(static_cast<std::streamoff>(data_offset))) {
        throw std::invalid_argument("WAVE has no readable samples.");
    }
}

std::size_t WaveReader::read_samples(std::span<std::int16_t> destination) {
    auto const samples = destination.first(std::min(destination.size(), remaining_));
    if (!samples.empty() && !input_.read(reinterpret_cast<char*>(samples.data()), static_cast<std::streamsize>(samples.size_bytes()))) {
        throw std::runtime_error("Incomplete WAVE sample read.");
    }
    remaining_ -= samples.size();
    return samples.size();
}

Sound decode_wave(std::span<std::byte const> file) {
    std::ispanstream input{std::span(reinterpret_cast<char const*>(file.data()), file.size())};
    WaveReader       reader(input);
    Sound            sound{reader.sample_rate(), std::vector<std::int16_t>(reader.remaining())};
    static_cast<void>(reader.read_samples(sound.pcm));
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
