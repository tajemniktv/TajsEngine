#include "engine/runtime/light_replication.h"

#include "engine/runtime/play_session.h"

#include <limits>
#include <stdexcept>

namespace tajs::runtime {
namespace {
void validate_stream(PlaySession const& session, LightStreamId stream) {
    if (!stream.root_scene || !stream.episode || !session.level().has<scene::LightComponent>(stream.light)) {
        throw std::invalid_argument("Light replication requires a root Scene ID, a live light and a nonzero episode.");
    }
}
} // namespace

LightDatagram::LightDatagram(LightStreamId stream, std::uint64_t sequence, scene::LightComponent const& light)
    : stream_(stream), sequence_(sequence), kind_(light.kind), intensity_(light.properties.intensity) {}

LightAuthority::LightAuthority(PlaySession& session, LightStreamId stream) : session_(session), stream_(stream) {
    validate_stream(session_, stream_);
}

LightDatagram LightAuthority::heartbeat() {
    if (sequence_ == std::numeric_limits<std::uint64_t>::max()) {
        throw std::overflow_error("Light replication sequence exhausted. Start a new episode.");
    }
    auto const& light = session_.level().get<scene::LightComponent>(stream_.light);
    return {stream_, ++sequence_, light};
}

LightReplica::LightReplica(PlaySession& session, LightStreamId stream) : session_(session), stream_(stream) {
    validate_stream(session_, stream_);
}

bool LightReplica::receive(LightDatagram const& packet) {
    if (packet.stream_ != stream_ || packet.sequence_ <= last_sequence_) {
        return false;
    }
    auto const& light = session_.level().get<scene::LightComponent>(stream_.light);
    if (packet.kind_ != light.kind) {
        return false;
    }
    if (packet.intensity_ != light.properties.intensity) {
        session_.set_light_intensity(stream_.light, packet.intensity_);
    }
    last_sequence_ = packet.sequence_;
    return true;
}
} // namespace tajs::runtime
