#include "application/play_audio.h"
#include "engine/runtime/play_session.h"

#include <DirectXCollision.h>

#include <algorithm>
#include <fstream>
#include <stdexcept>
#include <utility>
#include <vector>

namespace tajs::application {
using namespace DirectX;

namespace {
audio::Source audition_source(scene::Camera const& camera, std::span<scene::EvaluatedStaticMeshSection const> sections, XMFLOAT3 position) {
    audio::Source result;
    auto const    source = XMLoadFloat3(&position);
    auto const    eye = XMLoadFloat3(&camera.position);
    XMStoreFloat3(&result.relative, XMVector3TransformCoord(source, camera.view()));
    auto const distance = XMVectorGetX(XMVector3Length(source - eye));
    if (distance > .02F) {
        auto const direction = (source - eye) / distance;
        // A cheap preview policy. Only opaque, shadow-casting bounds strictly
        // between the endpoints attenuate. A room enclosing both is ignored.
        result.occluded = std::ranges::any_of(sections, [&](auto const& section) {
            auto const& material = section.material;
            if (!section.casts_shadows || material.alpha_blend || material.alpha_cutoff > 0 || material.opacity < 1 ||
                material.transmission > 0 || material.null_interface) {
                return false;
            }
            BoundingBox box;
            BoundingBox::CreateFromPoints(box, XMLoadFloat3(&section.bounds.min), XMLoadFloat3(&section.bounds.max));
            float hit = 0;
            return box.Contains(eye) == DISJOINT && box.Contains(source) == DISJOINT && box.Intersects(eye, direction, hit) && hit > .01F &&
                   hit < distance - .01F;
        });
    }
    return result;
}
} // namespace

audio::Source audition_source(scene::RenderWorldSnapshot const& world, XMFLOAT3 position) {
    return audition_source(world.camera, world.sections, position);
}

void PlayAudio::start(runtime::PlayPublication const& world, std::filesystem::path const& path) {
    auto const bytes = std::filesystem::file_size(path);
    if (!bytes || bytes > audio::max_wave_bytes) {
        throw std::invalid_argument("Expected a mono PCM16 WAVE file of at most 16 MiB.");
    }
    std::ifstream          input(path, std::ios::binary);
    std::vector<std::byte> file(static_cast<std::size_t>(bytes));
    if (!input.read(reinterpret_cast<char*>(file.data()), static_cast<std::streamsize>(bytes))) {
        throw std::runtime_error("Cannot read the dropped WAVE file.");
    }
    auto     sound = audio::decode_wave(file);
    XMFLOAT3 position;
    XMStoreFloat3(&position, XMLoadFloat3(&world.listener.position) + world.listener.forward() * 3.F);
    if (!mixer_) {
        auto mixer = std::make_unique<audio::Mixer>();
        mixer->set_gain(audio::Bus::Ambience, .25F);
        mixer_ = std::move(mixer);
    }
    auto const next = mixer_->play(audio::Bus::Ambience, std::move(sound), audition_source(world, position), true);
    if (voice_) {
        mixer_->stop(voice_);
    }
    position_ = position;
    voice_ = next;
}

audio::Source audition_source(runtime::PlayPublication const& observation, XMFLOAT3 position) {
    return audition_source(observation.listener, observation.sections(), position);
}

void PlayAudio::update(runtime::PlayPublication const& observation) {
    if (voice_ && !mixer_->update(voice_, audition_source(observation, position_))) {
        stop();
    }
}

void PlayAudio::stop() {
    mixer_.reset();
    voice_ = 0;
}
} // namespace tajs::application
