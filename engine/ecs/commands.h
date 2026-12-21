#pragma once

#include "engine/ecs/world.h"

#include <optional>

namespace tajs::ecs {
// A batch binds to one World lifetime. Callbacks may edit existing entities in
// the supplied draft only. External side effects cannot be rolled back.
class CommandBuffer {
public:
    explicit CommandBuffer(World const& world) : epoch_(world.epoch()) {}

    template <class Function> void defer(Function&& function) {
        if (playing_) {
            throw std::logic_error("Cannot append to a TajsECS command buffer during playback.");
        }
        commands_.emplace_back(std::forward<Function>(function));
    }

    template <Component T> void set(Entity entity, T value) {
        defer([entity, value = std::move(value)](World& world) { world.set<T>(entity, value); });
    }

    template <Component T> void remove(Entity entity) {
        defer([entity](World& world) { world.remove<T>(entity); });
    }

    void destroy(Entity entity) {
        defer([entity](World& world) {
            if (!world.destroy(entity)) {
                throw std::out_of_range("A deferred TajsECS destroy targeted a stale entity.");
            }
        });
    }

    [[nodiscard]] std::size_t size() const noexcept { return commands_.size(); }
    [[nodiscard]] bool empty() const noexcept { return commands_.empty(); }

    void clear() {
        if (playing_) {
            throw std::logic_error("Cannot clear a TajsECS command buffer during playback.");
        }
        commands_.clear();
    }

    void playback(World& world) {
        world.require_write(true);
        if (world.epoch() != epoch_) {
            throw std::invalid_argument("TajsECS commands belong to a different world lifetime.");
        }
        if (playing_) {
            throw std::logic_error("TajsECS command playback is not reentrant.");
        }
        if (empty())
            return;
        playing_ = true;
        try {
            std::optional<World> draft;
            {
                World::CallbackGuard guard(world);
                draft.emplace(world);
                // This private copy continues the same lifetime. No new live
                // identity can escape from a batch that might still fail.
                draft->epoch_ = epoch_;
                draft->staging_ = true;
                auto commands = commands_;
                for (auto& command : commands) {
                    command(*draft);
                    if (draft->epoch() != epoch_)
                        throw std::invalid_argument("A deferred command reset its World.");
                }
            }
            draft->staging_ = false;
            world.swap(*draft);
        } catch (...) {
            playing_ = false;
            throw;
        }
        commands_.clear();
        playing_ = false;
    }

private:
    std::uint64_t                            epoch_;
    std::vector<std::function<void(World&)>> commands_;
    bool                                     playing_ = false;
};
} // namespace tajs::ecs
