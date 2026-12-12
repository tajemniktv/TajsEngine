#include "engine/runtime/level_simulation.h"
#include "engine/scene/scene_instances.h"

#include <algorithm>
#include <limits>
#include <stdexcept>
#include <utility>

namespace tajs::runtime {
LevelSimulation::LevelSimulation(scene::SceneDocument level, TickSchedule schedule, TickSystems systems)
    : level_(std::move(level)), schedule_(schedule), systems_(std::move(systems)) {
    if (schedule_.fixed_step <= std::chrono::nanoseconds::zero() || schedule_.max_fixed_ticks_per_frame == 0) {
        throw std::invalid_argument("Runtime needs a positive fixed step and catch-up budget.");
    }
    auto const empty_callback = [](auto const& callback) { return !callback; };
    if (std::ranges::any_of(systems_.fixed, empty_callback) || std::ranges::any_of(systems_.variable, empty_callback)) {
        throw std::invalid_argument("Runtime tick system callbacks cannot be empty.");
    }
    if (scene::needs_scene_resolution(level_)) {
        throw std::invalid_argument("Runtime needs a Level with linked entities already resolved.");
    }
}

physics::PhysicsWorld& LevelSimulation::enable_physics(assets::AssetDatabase const& database, DirectX::XMFLOAT3 focus) {
    if (advancing_ || faulted_ || physics_) {
        throw std::logic_error("Physics can only be enabled once, between frames of a live simulation.");
    }
    if (schedule_.fixed_step > std::chrono::milliseconds{100}) {
        throw std::invalid_argument("Physics requires a fixed step of at most 100 ms.");
    }
    physics_ = std::make_unique<physics::PhysicsWorld>(level_, database, focus);
    return *physics_;
}

void LevelSimulation::advance(std::chrono::nanoseconds elapsed) {
    if (advancing_ || faulted_) {
        throw std::logic_error("Cannot advance a running or faulted simulation.");
    }
    if (elapsed < std::chrono::nanoseconds::zero()) {
        throw std::invalid_argument("Runtime elapsed time must be nonnegative.");
    }
    if (elapsed > std::chrono::nanoseconds::max() - pending_) {
        throw std::overflow_error("Runtime pending time exceeded its range.");
    }

    pending_ += elapsed;
    advancing_ = true;
    try {
        for (unsigned steps = 0; steps < schedule_.max_fixed_ticks_per_frame && pending_ >= schedule_.fixed_step; ++steps) {
            if (completed_ticks_ == std::numeric_limits<std::uint64_t>::max()) {
                throw std::overflow_error("Runtime fixed tick index exceeded its range.");
            }
            FixedTick const tick{completed_ticks_ + 1, schedule_.fixed_step};
            advance_sky(tick);
            for (auto const& fixed_system : systems_.fixed) {
                fixed_system(level_, tick);
            }
            if (physics_) {
                physics_->step(std::chrono::duration<float>(tick.step).count());
            }
            pending_ -= tick.step;
            completed_ticks_ = tick.index;
        }

        VariableTick const tick{elapsed, pending_, completed_ticks_};
        for (auto const& variable_system : systems_.variable) {
            variable_system(level_, tick);
        }
    } catch (...) {
        faulted_ = true;
        advancing_ = false;
        throw;
    }
    advancing_ = false;
}

void LevelSimulation::set_light_intensity(scene::EntityId id, float intensity) {
    if (advancing_ || faulted_ || !level_.has<scene::LightComponent>(id)) {
        throw std::invalid_argument("Change light intensity between frames for a live light.");
    }
    auto light = level_.get<scene::LightComponent>(id);
    light.properties.intensity = intensity;
    scene::validate_light(light.kind, light.properties);
    level_.set(id, light);
}

void LevelSimulation::set_sky_time(scene::EntityId id, std::uint32_t date, float hours, bool playing) {
    auto const* current = level_.try_get<scene::Environment>(id);
    if (advancing_ || faulted_ || id != level_.active_environment || !current || !current->sky_clock) {
        throw std::invalid_argument("Change sky time between frames for the active sky clock.");
    }
    auto  environment = *current;
    auto& clock = *environment.sky_clock;
    clock.date = date;
    clock.hours = hours;
    clock.playing = playing;
    scene::validate_environment(environment);
    level_.set(id, environment);
    sky_.reset();
}

void LevelSimulation::advance_sky(FixedTick const& tick) {
    auto const  entity = level_.active_environment;
    auto const* environment = level_.try_get<scene::Environment>(entity);
    if (!environment || !environment->sky_clock || !environment->sky_clock->playing) {
        sky_.reset();
        return;
    }

    auto const& current = *environment->sky_clock;
    if (!sky_ || sky_->entity != entity || sky_->last_sample != current) {
        sky_ = SkyPlayback{entity, tick.index - 1, current, current};
    }
    // Derive civil time from the playback origin so small steps survive float-hour rounding.
    double const seconds = std::chrono::duration<double>(tick.step).count() * static_cast<double>(tick.index - sky_->starting_tick);
    auto const   next = scene::advance_sky_clock(sky_->origin, seconds * sky_->origin.minutes_per_second);
    if (next != current) {
        level_.patch<scene::Environment>(entity, [&](auto& value) { value.sky_clock = next; });
        sky_->last_sample = next;
    }
}
} // namespace tajs::runtime
