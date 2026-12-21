#pragma once

#include "engine/ecs/entity.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <concepts>
#include <functional>
#include <memory>
#include <span>
#include <stdexcept>
#include <string_view>
#include <tuple>
#include <typeindex>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

namespace tajs::ecs {

class CommandBuffer;

// Copying supports editor snapshots. Nonthrowing relocation makes swap/pop and prepared
// multi-component commits safe. Components can still have throwing copy constructors.
template <class T>
concept Component = std::same_as<T, std::remove_cvref_t<T>> && std::is_copy_constructible_v<T> && std::is_nothrow_move_constructible_v<T> &&
                    std::is_nothrow_move_assignable_v<T> && std::is_nothrow_destructible_v<T>;

struct PoolStats {
    std::string_view type_name;
    std::size_t      size = 0;
    std::size_t      capacity = 0;
    std::size_t      allocated_bytes = 0;
    Revision         revision = 0;
    Revision         structural_revision = 0;
};

namespace detail {
inline std::uint64_t next_world_epoch() {
    static std::atomic<std::uint64_t> next{1};
    auto                              candidate = next.load(std::memory_order_relaxed);
    do {
        if (candidate == std::numeric_limits<std::uint64_t>::max()) {
            throw std::overflow_error("TajsECS world identity space exhausted.");
        }
    } while (!next.compare_exchange_weak(candidate, candidate + 1U, std::memory_order_relaxed));
    return candidate;
}

template <class T> void reserve_append(std::vector<T>& values) {
    if (values.size() < values.capacity()) {
        return;
    }
    if (values.size() == values.max_size()) {
        throw std::length_error("TajsECS component storage exhausted.");
    }
    auto const remaining = values.max_size() - values.size();
    auto const growth = std::min(remaining, std::max<std::size_t>(8U, values.size()));
    values.reserve(values.size() + growth);
}

class PoolBase {
public:
    virtual ~PoolBase() = default;
    virtual std::unique_ptr<PoolBase> clone() const = 0;
    virtual bool erase(std::uint32_t slot, Revision change) noexcept = 0;
    virtual std::span<std::uint32_t const> slots() const noexcept = 0;
    virtual PoolStats stats() const noexcept = 0;
};

template <Component T> class Pool final : public PoolBase {
public:
    std::unique_ptr<PoolBase> clone() const override { return std::make_unique<Pool>(*this); }
    std::span<std::uint32_t const> slots() const noexcept override { return slots_; }

    [[nodiscard]] bool contains(std::uint32_t slot) const noexcept { return slot < sparse_.size() && sparse_[slot] != invalid_slot; }

    [[nodiscard]] T const* get(std::uint32_t slot) const noexcept { return contains(slot) ? &values_[sparse_[slot]] : nullptr; }

    [[nodiscard]] Revision revision(std::uint32_t slot) const noexcept { return contains(slot) ? revisions_[sparse_[slot]] : 0; }

    // Allocations may invalidate references, but failed preparation does not change
    // component membership, values, or revisions.
    void prepare(std::uint32_t slot) {
        if (contains(slot)) {
            return;
        }
        if (slot >= sparse_.size()) {
            sparse_.resize(static_cast<std::size_t>(slot) + 1U, invalid_slot);
        }
        if (values_.size() >= invalid_slot) {
            throw std::length_error("TajsECS component pool exhausted.");
        }
        reserve_append(values_);
        reserve_append(slots_);
        reserve_append(revisions_);
    }

    void reserve(std::size_t count) {
        values_.reserve(count);
        slots_.reserve(count);
        revisions_.reserve(count);
        sparse_.reserve(count);
    }

    T const& set(std::uint32_t slot, T value, Revision change) {
        if (contains(slot)) {
            auto const row = sparse_[slot];
            values_[row] = std::move(value);
            revisions_[row] = change;
            revision_ = change;
            return values_[row];
        }
        prepare(slot);
        auto const row = static_cast<std::uint32_t>(values_.size());
        values_.push_back(std::move(value));
        slots_.push_back(slot);
        revisions_.push_back(change);
        sparse_[slot] = row;
        revision_ = structural_revision_ = change;
        return values_.back();
    }

    bool erase(std::uint32_t slot, Revision change) noexcept override {
        if (!contains(slot)) {
            return false;
        }
        auto const row = sparse_[slot];
        auto const last = static_cast<std::uint32_t>(values_.size() - 1U);
        if (row != last) {
            values_[row] = std::move(values_[last]);
            slots_[row] = slots_[last];
            revisions_[row] = revisions_[last];
            sparse_[slots_[row]] = row;
        }
        values_.pop_back();
        slots_.pop_back();
        revisions_.pop_back();
        sparse_[slot] = invalid_slot;
        revision_ = structural_revision_ = change;
        return true;
    }

    PoolStats stats() const noexcept override {
        return {.type_name = typeid(T).name(),
                .size = values_.size(),
                .capacity = values_.capacity(),
                .allocated_bytes = values_.capacity() * sizeof(T) + slots_.capacity() * sizeof(std::uint32_t) +
                                   sparse_.capacity() * sizeof(std::uint32_t) + revisions_.capacity() * sizeof(Revision),
                .revision = revision_,
                .structural_revision = structural_revision_};
    }

private:
    std::vector<T>             values_;
    std::vector<std::uint32_t> slots_;
    std::vector<std::uint32_t> sparse_;
    std::vector<Revision>      revisions_;
    Revision                   revision_ = 0;
    Revision                   structural_revision_ = 0;
};
} // namespace detail

// Storage is owned by this world; there is no second entity/object representation.
// Published immutable worlds allow concurrent queries. The counter guards against
// structural mutation in callbacks. Writers still require exclusive ownership.
// A component reference lasts until its pool grows, erases, replaces, or the world resets.
class World {
public:
    World() : epoch_(detail::next_world_epoch()) {}

    // Copies preserve slot/generation numbers, but deliberately invalidate source handles.
    // Embedded runtime handles inside user components are not automatically remapped.
    World(World const& other)
        : slots_(other.slots_), live_(other.live_), free_(other.free_), epoch_(detail::next_world_epoch()), revision_(other.revision_),
          structural_revision_(other.structural_revision_) {
        pools_.reserve(other.pools_.size());
        for (auto const& [type, pool] : other.pools_) {
            pools_.emplace(type, pool->clone());
        }
    }

    // Lifetime allocation and active query/patch guards can report failures.
    World(World&& other) noexcept(false) : World() { swap(other); }

    World& operator=(World const& other) {
        require_write(true);
        if (this != &other) {
            World copy(other);
            swap(copy);
        }
        return *this;
    }

    World& operator=(World&& other) noexcept(false) {
        require_write(true);
        if (this != &other) {
            World moved(std::move(other));
            swap(moved);
        }
        return *this;
    }

    void swap(World& other) noexcept(false) {
        require_write(true);
        other.require_write(true);
        if (staging_ || other.staging_)
            throw std::logic_error("Cannot transfer a deferred World draft.");
        using std::swap;
        swap(slots_, other.slots_);
        swap(live_, other.live_);
        swap(free_, other.free_);
        swap(pools_, other.pools_);
        swap(epoch_, other.epoch_);
        swap(revision_, other.revision_);
        swap(structural_revision_, other.structural_revision_);
    }

    [[nodiscard]] std::uint64_t epoch() const noexcept { return epoch_; }
    [[nodiscard]] Revision revision() const noexcept { return revision_; }
    [[nodiscard]] Revision structural_revision() const noexcept { return structural_revision_; }
    [[nodiscard]] std::size_t size() const noexcept { return live_.size(); }
    [[nodiscard]] bool empty() const noexcept { return live_.empty(); }
    [[nodiscard]] ChangeCursor cursor() const noexcept { return {epoch_, revision_, structural_revision_}; }

    [[nodiscard]] bool changed_since(ChangeCursor before) const noexcept { return before.epoch != epoch_ || before.revision != revision_; }

    [[nodiscard]] bool structure_changed_since(ChangeCursor before) const noexcept {
        return before.epoch != epoch_ || before.structural_revision != structural_revision_;
    }

    void ensure_revision_capacity(std::size_t count) const {
        if (count > std::numeric_limits<Revision>::max() - revision_) {
            throw std::overflow_error("TajsECS world revision space exhausted.");
        }
    }

    // Scene document order or other owning-framework structure can change without a
    // component insertion. Consumers must still rebuild index-dependent derived data.
    void touch_structure() {
        require_write(true);
        ensure_revision_capacity(1U);
        structural_revision_ = ++revision_;
    }

    void reserve(std::size_t count) {
        require_write(true);
        if (count >= invalid_slot) {
            throw std::length_error("TajsECS entity storage exhausted.");
        }
        slots_.reserve(count);
        live_.reserve(count);
        free_.reserve(count);
    }

    template <Component T> void reserve(std::size_t count) {
        require_write(true);
        assure_pool<T>().reserve(count);
    }

    [[nodiscard]] Entity create() {
        require_write(true);
        if (staging_)
            throw std::logic_error("Deferred creation requires a batch-local identity.");
        ensure_revision_capacity(1U);
        detail::reserve_append(live_);
        std::uint32_t slot;
        if (free_.empty()) {
            if (slots_.size() >= invalid_slot) {
                throw std::length_error("TajsECS entity identity space exhausted.");
            }
            detail::reserve_append(slots_);
            // A caller may abandon a newly created entity if preparing its components
            // fails. Keep room for that rollback before publishing the entity.
            detail::reserve_append(free_);
            slot = static_cast<std::uint32_t>(slots_.size());
            slots_.push_back({});
        } else {
            slot = free_.back();
            free_.pop_back();
        }
        auto& entry = slots_[slot];
        entry.alive = true;
        entry.row = static_cast<std::uint32_t>(live_.size());
        live_.push_back(slot);
        structural_revision_ = ++revision_;
        return {slot, entry.generation, epoch_};
    }

    [[nodiscard]] bool valid(Entity entity) const noexcept {
        return entity.world == epoch_ && entity.slot < slots_.size() && slots_[entity.slot].alive &&
               entity.generation == slots_[entity.slot].generation;
    }

    [[nodiscard]] Entity entity_at_slot(std::uint32_t slot) const noexcept {
        return slot < slots_.size() && slots_[slot].alive ? Entity{slot, slots_[slot].generation, epoch_} : Entity{};
    }

    bool destroy(Entity entity) {
        require_write(true);
        if (!valid(entity)) {
            return false;
        }
        ensure_revision_capacity(1U);
        auto&      entry = slots_[entity.slot];
        bool const reusable = entry.generation != std::numeric_limits<std::uint32_t>::max();
        if (reusable) {
            detail::reserve_append(free_);
        }
        auto const change = revision_ + 1U;
        for (auto& [type, pool] : pools_) {
            static_cast<void>(type);
            pool->erase(entity.slot, change);
        }
        auto const last = live_.back();
        live_[entry.row] = last;
        slots_[last].row = entry.row;
        live_.pop_back();
        entry.alive = false;
        entry.row = invalid_slot;
        if (reusable) {
            ++entry.generation;
            free_.push_back(entity.slot);
        }
        revision_ = structural_revision_ = change;
        return true;
    }

    void clear() {
        require_write(true);
        auto const replacement_epoch = detail::next_world_epoch();
        pools_.clear();
        slots_.clear();
        live_.clear();
        free_.clear();
        epoch_ = replacement_epoch;
        revision_ = structural_revision_ = 0;
    }

    template <Component T> [[nodiscard]] T const* try_get(Entity entity) const noexcept {
        auto const* pool = find_pool<T>();
        return valid(entity) && pool != nullptr ? pool->get(entity.slot) : nullptr;
    }

    template <Component T> [[nodiscard]] T const& get(Entity entity) const {
        if (auto const* value = try_get<T>(entity)) {
            return *value;
        }
        throw std::out_of_range("TajsECS entity is stale or does not have the requested component.");
    }

    template <Component T> [[nodiscard]] bool contains(Entity entity) const noexcept { return try_get<T>(entity) != nullptr; }

    template <Component T> [[nodiscard]] bool has(Entity entity) const noexcept { return contains<T>(entity); }

    template <Component T> [[nodiscard]] Revision revision(Entity entity) const noexcept {
        auto const* pool = find_pool<T>();
        return valid(entity) && pool != nullptr ? pool->revision(entity.slot) : 0;
    }

    template <Component T> [[nodiscard]] bool changed_since(ChangeCursor before) const noexcept {
        if (before.epoch != epoch_ || before.revision > revision_) {
            return true;
        }
        auto const* pool = find_pool<T>();
        return pool != nullptr && pool->stats().revision > before.revision;
    }

    template <Component T> [[nodiscard]] std::size_t count() const noexcept {
        auto const* pool = find_pool<T>();
        return pool != nullptr ? pool->slots().size() : 0;
    }

    // Use prepare for every participating component before a no-allocation batch commit.
    // It must run outside views because reserve may relocate a pool's current values.
    template <Component T> void prepare(Entity entity) {
        require_write(true);
        require_entity(entity);
        assure_pool<T>().prepare(entity.slot);
    }

    template <Component T> T const& set(Entity entity, T value) {
        require_entity(entity);
        auto*      pool = find_pool<T>();
        bool const structural = pool == nullptr || !pool->contains(entity.slot);
        require_write(structural);
        ensure_revision_capacity(1U);
        auto const  change = revision_ + 1U;
        auto&       storage = pool != nullptr ? *pool : assure_pool<T>();
        auto const& result = storage.set(entity.slot, std::move(value), change);
        revision_ = change;
        if (structural) {
            structural_revision_ = change;
        }
        return result;
    }

    template <Component T, class... Args> T const& emplace(Entity entity, Args&&... args) {
        if (contains<T>(entity)) {
            throw std::invalid_argument("TajsECS component already exists.");
        }
        return set<T>(entity, T(std::forward<Args>(args)...));
    }

    // Draft construction and the callback run under the same guard: user-defined
    // copies cannot invalidate the cached pool or publish nested writes either.
    // Throws leave this component unchanged; only the completed draft is committed.
    template <Component T, class Function> void patch(Entity entity, Function&& function) {
        require_write(false);
        auto*       pool = find_pool<T>();
        auto const* current = valid(entity) && pool != nullptr ? pool->get(entity.slot) : nullptr;
        if (current == nullptr) {
            throw std::out_of_range("TajsECS entity is stale or does not have the requested component.");
        }
        CallbackGuard guard(*this);
        T             draft = *current;
        std::invoke(std::forward<Function>(function), draft);
        ensure_revision_capacity(1U);
        auto const change = revision_ + 1U;
        pool->set(entity.slot, std::move(draft), change);
        revision_ = change;
    }

    template <Component T> bool remove(Entity entity) {
        require_entity(entity);
        auto* pool = find_pool<T>();
        if (pool == nullptr || !pool->contains(entity.slot)) {
            return false;
        }
        require_write(true);
        ensure_revision_capacity(1U);
        auto const change = revision_ + 1U;
        pool->erase(entity.slot, change);
        revision_ = structural_revision_ = change;
        return true;
    }

    // Queries preserve no order. Source/document order belongs to the scene framework.
    // Structural writes are rejected until the last nested query completes.
    // Queries read live content, not a snapshot: a nonstructural patch can affect later
    // callbacks in this query. Externally synchronize consumers that require a snapshot.
    // Query callbacks are borrowed and repeatedly invoked as lvalues.
    template <Component... Types, class Function> void each(Function&& function) const { // NOLINT(cppcoreguidelines-missing-std-forward)
        QueryGuard guard(*this);
        if constexpr (sizeof...(Types) == 0) {
            for (auto const slot : live_) {
                std::invoke(function, entity_at_slot(slot));
            }
        } else {
            auto const                                                  typed = std::tuple{find_pool<Types>()...};
            std::array<detail::PoolBase const*, sizeof...(Types)> const pools{find_pool<Types>()...};
            if (std::ranges::find(pools, nullptr) != pools.end()) {
                return;
            }
            auto const* smallest = *std::ranges::min_element(pools, {}, [](auto const* pool) { return pool->slots().size(); });
            for (auto const slot : smallest->slots()) {
                std::apply(
                    [&](auto const*... pool) {
                        if ((pool->contains(slot) && ...)) {
                            std::invoke(function, entity_at_slot(slot), *pool->get(slot)...);
                        }
                    },
                    typed);
            }
        }
    }

    // Resolve pools once, then test row revisions without a type-map lookup per row.
    // Only surviving members are returned. A consumer must separately handle
    // structure_changed_since(cursor), including removals and a world epoch reset.
    // The callback is borrowed and repeatedly invoked as an lvalue.
    template <Component... Types, class Function>
        requires(sizeof...(Types) > 0)
    void each_changed(ChangeCursor before, Function&& function) const { // NOLINT(cppcoreguidelines-missing-std-forward)
        QueryGuard                                                  guard(*this);
        auto const                                                  typed = std::tuple{find_pool<Types>()...};
        std::array<detail::PoolBase const*, sizeof...(Types)> const pools{find_pool<Types>()...};
        if (std::ranges::find(pools, nullptr) != pools.end()) {
            return;
        }
        bool const all = before.epoch != epoch_ || before.revision > revision_;
        if (!all && std::ranges::none_of(pools, [&](auto const* pool) { return pool->stats().revision > before.revision; })) {
            return;
        }
        auto const* smallest = *std::ranges::min_element(pools, {}, [](auto const* pool) { return pool->slots().size(); });
        for (auto const slot : smallest->slots()) {
            std::apply(
                [&](auto const*... pool) {
                    if ((pool->contains(slot) && ...) && (all || ((pool->revision(slot) > before.revision) || ...))) {
                        std::invoke(function, entity_at_slot(slot), *pool->get(slot)...);
                    }
                },
                typed);
        }
    }

    [[nodiscard]] std::vector<PoolStats> pool_stats() const {
        std::vector<PoolStats> result;
        result.reserve(pools_.size());
        for (auto const& [type, pool] : pools_) {
            static_cast<void>(type);
            result.push_back(pool->stats());
        }
        std::ranges::sort(result, {}, &PoolStats::type_name);
        return result;
    }

private:
    friend class CommandBuffer;

    struct Slot {
        std::uint32_t generation = 1;
        std::uint32_t row = invalid_slot;
        bool          alive = false;
    };

    class QueryGuard {
    public:
        explicit QueryGuard(World const& world) : world_(world) { ++world_.queries_; }
        ~QueryGuard() { --world_.queries_; }
        QueryGuard(QueryGuard const&) = delete;
        QueryGuard& operator=(QueryGuard const&) = delete;

    private:
        World const& world_;
    };

    class CallbackGuard {
    public:
        explicit CallbackGuard(World& world) : world_(world) { ++world_.callbacks_; }
        ~CallbackGuard() { --world_.callbacks_; }
        CallbackGuard(CallbackGuard const&) = delete;
        CallbackGuard& operator=(CallbackGuard const&) = delete;

    private:
        World& world_;
    };

    void require_entity(Entity entity) const {
        if (!valid(entity)) {
            throw std::out_of_range("TajsECS entity handle belongs to another world or has expired.");
        }
    }

    void require_write(bool structural) const {
        if (callbacks_ != 0U) {
            throw std::logic_error("TajsECS callbacks may edit only their supplied draft.");
        }
        if (structural && queries_ != 0U) {
            throw std::logic_error("TajsECS structural mutation during a query must be deferred.");
        }
    }

    template <Component T> detail::Pool<T> const* find_pool() const noexcept {
        auto const found = pools_.find(std::type_index(typeid(T)));
        return found != pools_.end() ? static_cast<detail::Pool<T> const*>(found->second.get()) : nullptr;
    }

    template <Component T> detail::Pool<T>* find_pool() noexcept {
        auto const found = pools_.find(std::type_index(typeid(T)));
        return found != pools_.end() ? static_cast<detail::Pool<T>*>(found->second.get()) : nullptr;
    }

    template <Component T> detail::Pool<T>& assure_pool() {
        auto const type = std::type_index(typeid(T));
        if (auto const found = pools_.find(type); found != pools_.end()) {
            return *static_cast<detail::Pool<T>*>(found->second.get());
        }
        auto  pool = std::make_unique<detail::Pool<T>>();
        auto* result = pool.get();
        pools_.emplace(type, std::move(pool));
        return *result;
    }

    std::vector<Slot>                                                      slots_;
    std::vector<std::uint32_t>                                             live_;
    std::vector<std::uint32_t>                                             free_;
    std::unordered_map<std::type_index, std::unique_ptr<detail::PoolBase>> pools_;
    std::uint64_t                                                          epoch_;
    Revision                                                               revision_ = 0;
    Revision                                                               structural_revision_ = 0;
    mutable std::atomic_size_t                                             queries_{};
    std::size_t                                                            callbacks_ = 0;
    bool                                                                   staging_ = false;
};

inline void swap(World& first, World& second) noexcept(false) { first.swap(second); }
} // namespace tajs::ecs
