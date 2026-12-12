#pragma once

#include "engine/entity_graph/entity_graph.h"

#include <cstdint>

namespace tajs::runtime {
class PlaySession;

// The host supplies a fresh nonzero episode whenever the authority restarts.
// All participants start from the same Scene revision.
struct LightStreamId {
    assets::AssetId root_scene{};
    scene::EntityId light = 0;
    std::uint64_t   episode = 0;
    bool operator==(LightStreamId const&) const = default;
};

// In-process unreliable transport. The host can copy, delay or drop each
// datagram independently per client. Only the authority produces snapshots.
class LightDatagram {
    friend class LightAuthority;
    friend class LightReplica;
    LightDatagram(LightStreamId stream, std::uint64_t sequence, scene::LightComponent const& light);

    LightStreamId    stream_;
    std::uint64_t    sequence_;
    scene::LightKind kind_;
    float            intensity_;
};

// Both endpoints borrow their session for their lifetime. The host calls
// heartbeat between frames even when the light has not changed.
class LightAuthority {
public:
    LightAuthority(PlaySession& session, LightStreamId stream);
    LightAuthority(LightAuthority const&) = delete;
    LightAuthority& operator=(LightAuthority const&) = delete;

    [[nodiscard]] LightDatagram heartbeat();

private:
    PlaySession const& session_;
    LightStreamId      stream_;
    std::uint64_t      sequence_ = 0;
};

class LightReplica {
public:
    LightReplica(PlaySession& session, LightStreamId stream);
    LightReplica(LightReplica const&) = delete;
    LightReplica& operator=(LightReplica const&) = delete;

    // Returns true for a fresh snapshot, including an unchanged heartbeat.
    // As with local edits, the next PlaySession::advance publishes the change.
    [[nodiscard]] bool receive(LightDatagram const& packet);

private:
    PlaySession&  session_;
    LightStreamId stream_;
    std::uint64_t last_sequence_ = 0;
};
} // namespace tajs::runtime
