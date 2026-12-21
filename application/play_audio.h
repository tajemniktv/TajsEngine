#pragma once

#include "engine/audio/spatial_audio.h"
#include "engine/scene/render_world.h"

#include <filesystem>
#include <memory>

namespace tajs::runtime {
struct PlayPublication;
}

namespace tajs::application {
// A transient sound check for the Play window. Each window owns one listener
// and an optional independent device. It never writes to the project catalog.
[[nodiscard]] audio::Source audition_source(scene::RenderWorldSnapshot const& world, DirectX::XMFLOAT3 position);
[[nodiscard]] audio::Source audition_source(runtime::PlayPublication const& observation, DirectX::XMFLOAT3 position);
class PlayAudio {
public:
    void start(scene::RenderWorldSnapshot const& world, std::filesystem::path const& path);
    void update(runtime::PlayPublication const& observation);
    void stop();
    [[nodiscard]] bool playing() const { return voice_ != 0; }

private:
    std::unique_ptr<audio::Mixer> mixer_;
    DirectX::XMFLOAT3             position_{};
    audio::VoiceId                voice_ = 0;
};
} // namespace tajs::application
