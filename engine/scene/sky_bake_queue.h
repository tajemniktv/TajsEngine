#pragma once

#include "engine/scene/render_world.h"

#include <array>
#include <condition_variable>
#include <cstdint>
#include <exception>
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
};

// Driven by one viewport thread. The worker keeps one in-flight bake and one
// replaceable request. A publication always pairs the HDR with its light state.
class SkyBakeQueue {
public:
    using BakeImage = std::function<std::shared_ptr<std::vector<std::uint8_t> const>(SkyBakeRequest const&)>;

    // The baker can run on both the viewport thread and the worker.
    explicit SkyBakeQueue(BakeImage baker = {});
    SkyBakePublication resolve(SkyBakeRequest request);
    [[nodiscard]] bool ready() const;
    [[nodiscard]] bool pending() const;
    void seed_from(SkyBakeQueue const& source);
    void reset();

private:
    struct Job {
        std::uint64_t  serial;
        SkyBakeRequest request;
    };

    struct Completed {
        Job                                              job;
        std::shared_ptr<std::vector<std::uint8_t> const> encoded;
        std::exception_ptr                               error{};
    };

    void discard_pending();
    void collect(SkyBakeRequest const& request);
    void work(std::stop_token stop);

    mutable std::mutex          mutex_;
    std::condition_variable_any wake_;
    std::optional<Job>          pending_, running_;
    std::optional<Completed>    complete_, published_;
    std::uint64_t               serial_ = 0;
    std::uint64_t               discard_through_ = 0;
    BakeImage                   bake_image_;
    std::jthread                worker_;
};
} // namespace tajs::scene
