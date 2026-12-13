#pragma once

#include "engine/core/background_request.h"
#include "engine/scene/render_world.h"

#include <array>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <stop_token>
#include <thread>
#include <vector>

namespace tajs::scene {
struct SkyBakeRequest {
    assets::AssetId                 texture;
    EntityId                        environment_entity = 0;
    std::array<float, 4>            world_to_environment{0, 0, 0, 1};
    float                           yaw_degrees = 0;
    assets::ProceduralSkyParameters parameters;
    assets::ProceduralSkySun        sun;
    assets::ProceduralSkyState      state;
    CelestialSky                    celestial;
};

struct SkyBakePublication {
    CelestialSky                                     celestial;
    std::shared_ptr<std::vector<std::uint8_t> const> encoded;
    std::array<float, 4>                             world_to_environment{0, 0, 0, 1};
    float                                            yaw_degrees = 0;
};

struct SkyBakeStats {
    core::BackgroundTiming last{};
    std::size_t            queued_input_bytes = 0;
    std::uint64_t          coalesced = 0;
};

// Driven by one viewport thread. The worker keeps one in-flight bake and one
// replaceable request. A publication always pairs the HDR with its light state.
class SkyBakeQueue {
public:
    using Image = std::shared_ptr<std::vector<std::uint8_t> const>;
    using BakeImage = std::function<Image(SkyBakeRequest const&, std::stop_token)>;

    // The baker can run on both the viewport thread and the worker.
    explicit SkyBakeQueue(BakeImage baker = {});
    ~SkyBakeQueue();
    SkyBakePublication resolve(SkyBakeRequest request);
    [[nodiscard]] bool ready() const;
    [[nodiscard]] bool pending() const;
    [[nodiscard]] SkyBakeStats stats() const;
    void seed_from(SkyBakeQueue const& source);
    void reset();

private:
    struct Job {
        SkyBakeRequest          request;
        core::BackgroundRequest work{sizeof(SkyBakeRequest)};
    };

    struct Published {
        SkyBakeRequest request;
        Image          encoded;
    };

    struct Completed {
        Job                               job;
        core::BackgroundCompletion<Image> result;
    };

    void discard_pending(std::unique_lock<std::mutex>& lock);
    void collect(SkyBakeRequest const& request);
    void work(std::stop_token stop);

    mutable std::mutex          mutex_;
    std::condition_variable_any wake_;
    std::optional<Job>          pending_, running_;
    std::optional<Completed>    complete_;
    std::optional<Published>    published_;
    SkyBakeStats                stats_;
    BakeImage                   bake_image_;
    std::jthread                worker_;
};
} // namespace tajs::scene
