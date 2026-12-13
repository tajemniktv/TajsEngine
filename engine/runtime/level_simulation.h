#pragma once

#include "engine/physics/physics_world.h"
#include "engine/scene/document.h"

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

namespace tajs::runtime {
struct TickSchedule {
    std::chrono::nanoseconds fixed_step{std::chrono::milliseconds{20}};
    unsigned                 max_fixed_ticks_per_frame = 8;
};

struct FixedTick {
    std::uint64_t            index; // One-based within a simulation lifetime.
    std::chrono::nanoseconds step;
};

struct VariableTick {
    std::chrono::nanoseconds elapsed;
    std::chrono::nanoseconds pending_fixed_time;
    std::uint64_t            completed_fixed_ticks;
};

struct TickSystems {
    using Fixed = std::function<void(scene::SceneDocument&, FixedTick const&)>;
    using Variable = std::function<void(scene::SceneDocument const&, VariableTick const&)>;
    std::vector<Fixed>    fixed{};
    std::vector<Variable> variable{};
};

// Owns one live Level on the calling thread. Hosts materialize linked entities before handing it over.
// The simulation has a stable address for callbacks throughout its lifetime.
class LevelSimulation {
public:
    explicit LevelSimulation(scene::SceneDocument level, TickSchedule schedule = {}, TickSystems systems = {});
    LevelSimulation(LevelSimulation const&) = delete;
    LevelSimulation& operator=(LevelSimulation const&) = delete;

    [[nodiscard]] scene::SceneDocument const& level() const { return level_; }
    [[nodiscard]] std::uint64_t completed_fixed_ticks() const { return completed_ticks_; }

    // Install once between frames. The world and its transient body handles live until the simulation ends.
    physics::PhysicsWorld& enable_physics(assets::AssetDatabase const& database, DirectX::XMFLOAT3 focus = {});
    [[nodiscard]] physics::PhysicsWorld* physics_world() { return physics_.get(); }

    // Each fixed step runs the sky clock, fixed systems, then optional physics. Variable systems run once per frame.
    // Excess fixed time carries forward. A system exception faults this simulation because writes may be partial.
    void advance(std::chrono::nanoseconds elapsed);
    void set_light_intensity(scene::EntityId id, float intensity);
    void set_sky_time(scene::EntityId id, std::uint32_t date, float hours, bool playing);

private:
    struct SkyPlayback {
        scene::EntityId entity;
        std::uint64_t   starting_tick;
        scene::SkyClock origin;
        scene::SkyClock last_sample;
    };

    void advance_sky(FixedTick const& tick);

    scene::SceneDocument                   level_;
    TickSchedule                           schedule_;
    TickSystems                            systems_;
    std::unique_ptr<physics::PhysicsWorld> physics_;
    std::optional<SkyPlayback>             sky_;
    std::chrono::nanoseconds               pending_{};
    std::uint64_t                          completed_ticks_ = 0;
    bool                                   advancing_ = false;
    bool                                   faulted_ = false;
};
} // namespace tajs::runtime
