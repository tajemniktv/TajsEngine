#include "engine/audio/spatial_audio.h"

#include <Windows.h>
#include <wrl/client.h>
#include <xaudio2.h>

#include <algorithm>
#include <format>
#include <map>
#include <string_view>
#include <utility>

namespace tajs::audio {
namespace {
void check(HRESULT result, std::string_view action) {
    if (FAILED(result)) {
        throw std::runtime_error(std::format("Could not {} (XAudio2 0x{:08x}).", action, static_cast<unsigned>(result)));
    }
}

struct Apartment {
    HRESULT result = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    Apartment() {
        // The editor may already own the thread's STA.
        if (result != RPC_E_CHANGED_MODE) {
            check(result, "initialize COM for audio");
        }
    }
    ~Apartment() {
        if (SUCCEEDED(result)) {
            CoUninitialize();
        }
    }
};

struct DestroyVoice {
    void operator()(IXAudio2Voice* voice) const { voice->DestroyVoice(); }
};
template <typename T> using Voice = std::unique_ptr<T, DestroyVoice>;

struct Channel {
    Sound                      sound;
    IXAudio2SubmixVoice*       bus = nullptr;
    Voice<IXAudio2SourceVoice> voice;
    void place(Source const& source) const {
        auto const gains = stereo_gains(source);
        check(voice->SetOutputMatrix(bus, 1, 2, gains.data()), "position the sound");
    }
    bool active() const {
        XAUDIO2_VOICE_STATE state{};
        voice->GetState(&state, XAUDIO2_VOICE_NOSAMPLESPLAYED);
        return state.BuffersQueued != 0;
    }
};
} // namespace

struct Mixer::Impl {
    // Reverse member destruction retires every voice before its destination,
    // samples and device. No user callback executes on the mixing thread.
    Apartment                                 apartment;
    Microsoft::WRL::ComPtr<IXAudio2>          engine;
    Voice<IXAudio2MasteringVoice>             master;
    std::array<Voice<IXAudio2SubmixVoice>, 2> buses;
    std::map<VoiceId, Channel>                channels;
    VoiceId                                   next = 1;

    Impl() {
        check(XAudio2Create(engine.GetAddressOf()), "create the audio device");
        IXAudio2MasteringVoice* output = nullptr;
        auto const              result = engine->CreateMasteringVoice(&output);
        if (result == XAUDIO2_E_DEVICE_INVALIDATED || result == HRESULT_FROM_WIN32(ERROR_NOT_FOUND)) {
            throw NoOutput("No default audio output is available.");
        }
        check(result, "open the default audio output");
        master.reset(output);
        for (auto& bus : buses) {
            IXAudio2SubmixVoice* submix = nullptr;
            check(engine->CreateSubmixVoice(&submix, 2, 48000), "create a stereo mix bus");
            bus.reset(submix);
        }
    }

    IXAudio2SubmixVoice* bus(Bus id) const { return buses.at(static_cast<std::size_t>(id)).get(); }
    auto active(VoiceId id) {
        auto it = channels.find(id);
        if (it != channels.end() && !it->second.active()) {
            channels.erase(it);
            return channels.end();
        }
        return it;
    }
};

Mixer::Mixer() : impl_(std::make_unique<Impl>()) {}
Mixer::~Mixer() = default;

void Mixer::set_gain(Bus bus, float gain) {
    if (!(gain >= 0 && gain <= 1)) {
        throw std::invalid_argument("Audio bus gain must be between zero and one.");
    }
    check(impl_->bus(bus)->SetVolume(gain), "change the audio bus level");
}

VoiceId Mixer::play(Bus bus, Sound sound, Source const& source, bool loop) {
    if (sound.pcm.empty() || sound.pcm.size() > max_wave_bytes / 2 || sound.sample_rate < 8000 || sound.sample_rate > 96000) {
        throw std::invalid_argument("Invalid PCM sample count or rate.");
    }
    auto& channels = impl_->channels;
    std::erase_if(channels, [](auto const& entry) { return !entry.second.active(); });
    if (channels.size() >= 16) {
        throw std::length_error("All 16 audio voices are active.");
    }
    WAVEFORMATEX const        format{WAVE_FORMAT_PCM, 1, sound.sample_rate, sound.sample_rate * 2, 2, 16, 0};
    Channel                   channel{std::move(sound), impl_->bus(bus), {}};
    XAUDIO2_SEND_DESCRIPTOR   destination{0, channel.bus};
    XAUDIO2_VOICE_SENDS const sends{1, &destination};
    IXAudio2SourceVoice*      voice = nullptr;
    check(impl_->engine->CreateSourceVoice(&voice, &format, 0, XAUDIO2_DEFAULT_FREQ_RATIO, nullptr, &sends), "create the sound source");
    channel.voice.reset(voice);
    channel.place(source);
    XAUDIO2_BUFFER buffer{};
    buffer.Flags = XAUDIO2_END_OF_STREAM;
    buffer.AudioBytes = static_cast<UINT32>(channel.sound.pcm.size() * sizeof(std::int16_t));
    buffer.pAudioData = reinterpret_cast<BYTE const*>(channel.sound.pcm.data());
    buffer.LoopCount = loop ? XAUDIO2_LOOP_INFINITE : 0;
    check(voice->SubmitSourceBuffer(&buffer), "submit PCM samples");
    check(voice->Start(), "start the sound");
    auto const id = impl_->next++;
    channels.emplace(id, std::move(channel));
    return id;
}

bool Mixer::update(VoiceId id, Source const& source) {
    auto const it = impl_->active(id);
    if (it == impl_->channels.end()) {
        return false;
    }
    it->second.place(source);
    return true;
}

bool Mixer::stop(VoiceId id) { return impl_->channels.erase(id) != 0; }
bool Mixer::playing(VoiceId id) { return impl_->active(id) != impl_->channels.end(); }
} // namespace tajs::audio
