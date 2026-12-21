#include "tests/support/environment.h"
#include "engine/ecs/commands.h"

#include <functional>
#include <iostream>
#include <optional>
#include <random>
#include <string>
#include <unordered_map>

namespace {
using namespace tajs::ecs;

struct Position {
    int x = 0;
    int y = 0;
    bool operator==(Position const&) const = default;
};
struct Velocity {
    int value = 0;
};
struct Name {
    std::string value;
};
struct ThrowingCopy {
    static inline bool fail = false;
    std::string        value;
    explicit ThrowingCopy(std::string text = {}) : value(std::move(text)) {}
    ThrowingCopy(ThrowingCopy const& other) : value(other.value) {
        if (fail) {
            throw std::runtime_error("Injected component copy failure.");
        }
    }
    ThrowingCopy& operator=(ThrowingCopy const&) = default;
    ThrowingCopy(ThrowingCopy&&) noexcept = default;
    ThrowingCopy& operator=(ThrowingCopy&&) noexcept = default;
};
struct ReentrantCopy {
    static inline std::function<void()> on_copy;
    int                                 value = 0;
    explicit ReentrantCopy(int initial = 0) : value(initial) {}
    ReentrantCopy(ReentrantCopy const& other) : value(other.value) {
        if (on_copy) {
            on_copy();
        }
    }
    ReentrantCopy& operator=(ReentrantCopy const&) = default;
    ReentrantCopy(ReentrantCopy&&) noexcept = default;
    ReentrantCopy& operator=(ReentrantCopy&&) noexcept = default;
};

using tajs::test::require;

template <class Exception, class Function> void rejects(Function&& function, char const* message) {
    bool rejected = false;
    try {
        function();
    } catch (Exception const&) {
        rejected = true;
    }
    require(rejected, message);
}

void handles_and_world_lifetimes() {
    World      world;
    World      other;
    auto const first = world.create();
    auto const unrelated = other.create();
    world.set(first, Position{17, 9});
    require(world.valid(first) && !other.valid(first) && !world.valid(unrelated), "Handles must belong to exactly one world.");
    require(world.destroy(first) && !world.valid(first), "Destroy must expire a live handle.");
    auto const replacement = world.create();
    require(replacement.slot == first.slot && replacement.generation != first.generation, "Recycled slots need new generations.");
    require(!world.has<Position>(first) && !world.has<Position>(replacement), "Reuse must not resurrect old components.");
    rejects<std::out_of_range>([&] { world.set(first, Position{}); }, "Stale writes must fail.");
    rejects<std::out_of_range>([&] { static_cast<void>(world.get<Position>(first)); }, "Stale reads must fail.");
    require(!world.destroy(first) && world.valid(replacement), "Destroying a stale handle must preserve its replacement.");
    world.set(replacement, Name{"Source"});
    world.set(replacement, Position{3, 4});
    rejects<std::out_of_range>([&] { world.patch<Position>(first, [](Position& value) { value.x = 99; }); },
                               "A cached pool cannot let a stale patch reach a recycled slot's replacement component.");
    require(world.get<Position>(replacement) == Position{3, 4}, "Rejected stale patches must preserve the replacement component.");
    auto const before_copy = world.cursor();

    World      copy(world);
    auto const copied = copy.entity_at_slot(replacement.slot);
    require(!copy.valid(replacement) && copied.generation == replacement.generation && copied.world != replacement.world,
            "Copies must use a fresh world identity while preserving the source slot mapping.");
    copy.patch<Name>(copied, [](Name& name) { name.value = "Independent"; });
    require(world.get<Name>(replacement).value == "Source" && copy.get<Name>(copied).value == "Independent",
            "Copied pools must not alias source data.");
    require(!world.changed_since(before_copy) && copy.changed_since(before_copy), "Copy epochs must invalidate foreign cursors.");

    World moved(std::move(copy));
    require(moved.valid(copied) && !copy.valid(copied) && copy.empty(), "Move transfers ownership without breaking transferred handles.");
    auto const source_reused = copy.create();
    require(!moved.valid(source_reused), "Moved-from worlds must be independently usable.");
    auto const previous_other = other.create();
    other = world;
    require(!other.valid(previous_other) && !other.valid(replacement),
            "Copy assignment must invalidate both foreign and replaced handles.");
    auto const reassigned = other.entity_at_slot(replacement.slot);
    require(other.get<Name>(reassigned).value == "Source", "Copy assignment must preserve values.");

    auto const before_clear = world.cursor();
    world.clear();
    auto const after_clear = world.create();
    require(!world.valid(replacement) && after_clear.world != replacement.world, "Clear must expire handles even when slots restart.");
    require(world.changed_since(before_clear) && world.structure_changed_since(before_clear), "Reset must invalidate consumer cursors.");
    require(!world.entity_at_slot(invalid_slot), "Invalid slots cannot create live handles.");
}

void pool_queries_and_revisions() {
    World world;
    world.reserve(1000);
    world.reserve<Position>(1000);
    std::vector<Entity> entities;
    for (int index = 0; index < 1000; ++index) {
        auto const entity = world.create();
        world.set(entity, Position{index, index * 2});
        if (index % 3 == 0) {
            world.set(entity, Velocity{index + 1});
        }
        entities.push_back(entity);
    }
    std::size_t visited = 0;
    world.each<Position, Velocity>([&](Entity entity, Position const& position, Velocity const& velocity) {
        require(world.valid(entity) && position.x % 3 == 0 && velocity.value == position.x + 1, "A joined query returned mismatched rows.");
        ++visited;
    });
    require(visited == 334, "Queries must visit the intersection exactly once.");
    world.each<Name>([](Entity, Name const&) { throw std::runtime_error("An absent pool must produce no query rows."); });
    require(world.count<Position>() == 1000 && world.count<Velocity>() == 334, "Component pool counts must be independent.");

    auto const renderer = world.cursor();
    auto const physics = world.cursor();
    auto const unchanged_revision = world.revision<Position>(entities[1]);
    world.patch<Position>(entities[0], [](Position& value) { value.x = 2000; });
    require(world.changed_since(renderer) && world.changed_since(physics), "Consumers must see changes independently.");
    require(!world.structure_changed_since(renderer) && world.changed_since<Position>(renderer) && !world.changed_since<Velocity>(renderer),
            "Content changes must be distinct from structural and unrelated type changes.");
    auto const consumed_renderer = world.cursor();
    require(!world.changed_since(consumed_renderer) && world.changed_since(physics),
            "Advancing one cursor must not consume another's changes.");

    require(world.remove<Position>(entities[0]), "Removing a present component should succeed.");
    require(world.structure_changed_since(consumed_renderer) && world.changed_since<Position>(consumed_renderer),
            "Consumers must observe removed components even though the row is gone.");
    require(world.revision<Position>(entities[1]) == unchanged_revision, "Dense relocation must preserve unrelated component versions.");
    auto const after_remove = world.cursor();
    require(!world.remove<Position>(entities[0]) && !world.changed_since(after_remove), "Removing an absent component is a no-op.");
    require(world.destroy(entities.back()), "Entity destruction should succeed.");
    require(world.changed_since<Position>(after_remove), "Destroy must publish changes for every removed component type.");
    visited = 0;
    world.each<>([&](Entity entity) {
        require(world.valid(entity), "Entity-only query produced a dead handle.");
        ++visited;
    });
    require(visited == world.size(), "Entity-only query must visit every live entity.");
    auto const old_structure = world.cursor();
    world.touch_structure();
    require(world.structure_changed_since(old_structure), "Framework reorder must invalidate structural cursors.");
    auto const stats = world.pool_stats();
    require(stats.size() == 2 &&
                std::ranges::all_of(stats, [](PoolStats const& pool) { return pool.capacity >= pool.size && pool.allocated_bytes > 0; }),
            "Pool diagnostics must describe allocated storage.");
}

void query_mutations_and_exception_safety() {
    World      world;
    auto const entity = world.create();
    world.set(entity, Position{1, 2});
    world.set(entity, ThrowingCopy{"original"});
    auto const before = world.cursor();
    rejects<std::runtime_error>(
        [&] {
            world.patch<Position>(entity, [](Position& value) {
                value.x = 99;
                throw std::runtime_error("Rejected edit");
            });
        },
        "Thrown edits must escape to the caller.");
    require(world.get<Position>(entity) == Position{1, 2} && !world.changed_since(before),
            "A rejected patch must leave data and revisions intact.");
    rejects<std::logic_error>([&] { world.patch<Position>(entity, [&](Position&) { world.destroy(entity); }); },
                              "Patch callbacks cannot invalidate their target through a nested world write.");
    require(world.valid(entity) && !world.changed_since(before), "Rejected nested mutation must preserve the world.");

    ThrowingCopy::fail = true;
    rejects<std::runtime_error>([&] { world.patch<ThrowingCopy>(entity, [](ThrowingCopy& value) { value.value = "changed"; }); },
                                "Throwing component copies must be propagated.");
    rejects<std::runtime_error>([&] { World copy(world); }, "Failed world copies must propagate their error.");
    ThrowingCopy::fail = false;
    require(world.get<ThrowingCopy>(entity).value == "original" && !world.changed_since(before), "Copy failures must preserve the source.");

    World      target;
    auto const original_target = target.create();
    target.set(original_target, Name{"Keep"});
    auto const target_cursor = target.cursor();
    ThrowingCopy::fail = true;
    rejects<std::runtime_error>([&] { target = world; }, "Copy assignment must propagate a failed component clone.");
    ThrowingCopy::fail = false;
    require(target.valid(original_target) && target.get<Name>(original_target).value == "Keep" && !target.changed_since(target_cursor),
            "Failed copy assignment must preserve destination identity and content.");

    world.each<Position>([&](Entity current, Position const&) {
        rejects<std::logic_error>([&] { static_cast<void>(world.create()); }, "Cannot grow entity storage during a query.");
        rejects<std::logic_error>([&] { world.destroy(current); }, "Cannot destroy a queried entity.");
        rejects<std::logic_error>([&] { world.remove<Position>(current); }, "Cannot erase a queried component.");
        rejects<std::logic_error>([&] { world.set(current, Velocity{1}); }, "Cannot add a component during a query.");
        rejects<std::logic_error>([&] { world.prepare<Name>(current); }, "Cannot reserve a pool during a query.");
        rejects<std::logic_error>([&] { world.clear(); }, "Cannot clear a queried world.");
        world.each<Position>([&](Entity nested, Position const&) { require(nested == current, "Nested views must remain valid."); });
        world.patch<Position>(current, [](Position& position) { position.x += 5; });
    });
    require(world.get<Position>(entity).x == 6 && !world.has<Velocity>(entity),
            "Nonstructural patches must work without leaking rejected edits.");
    rejects<std::runtime_error>([&] { world.each<Position>([](Entity, Position const&) { throw std::runtime_error("query failure"); }); },
                                "Query callback failures must escape.");
    auto const next = world.create();
    require(world.valid(next), "Query guards must unwind after callback exceptions.");
    auto const preflight = world.cursor();
    world.prepare<Name>(entity);
    world.prepare<Velocity>(entity);
    require(!world.changed_since(preflight) && !world.has<Name>(entity), "Preparation must not create logical component state.");
    world.ensure_revision_capacity(2);
    world.set(entity, Name{"Prepared"});
    world.set(entity, Velocity{3});
    require(world.get<Name>(entity).value == "Prepared" && world.get<Velocity>(entity).value == 3, "Prepared commits must work.");
}

void patch_draft_copy_reentrancy() {
    World      world;
    auto const entity = world.create();
    world.set(entity, ReentrantCopy{7});
    world.set(entity, Position{1, 2});
    auto const before = world.cursor();
    bool       called = false;

    ReentrantCopy::on_copy = [&] { world.clear(); };
    rejects<std::logic_error>([&] { world.patch<ReentrantCopy>(entity, [&](auto&) { called = true; }); },
                              "A component copy cannot reset its owning world before the patch callback starts.");
    ReentrantCopy::on_copy = {};
    require(!called && world.valid(entity) && world.get<ReentrantCopy>(entity).value == 7 && !world.changed_since(before),
            "Rejected copy reentrancy must preserve the cached pool, world lifetime, component and revisions.");

    ReentrantCopy::on_copy = [&] { world.set(entity, Position{90, 91}); };
    rejects<std::logic_error>([&] { world.patch<ReentrantCopy>(entity, [&](auto&) { called = true; }); },
                              "Draft copies must reject nested value writes as well as structural writes.");
    ReentrantCopy::on_copy = {};
    require(!called && world.get<Position>(entity) == Position{1, 2} && !world.changed_since(before),
            "A rejected draft copy cannot leave unrelated component changes behind.");

    ReentrantCopy::on_copy = [&] {
        require(world.get<Position>(entity) == Position{1, 2}, "Draft copies may read the owning world.");
        rejects<std::logic_error>([&] { world.remove<ReentrantCopy>(entity); },
                                  "A copy that catches nested-write rejection must still leave the pool intact.");
    };
    auto const position_revision = world.revision<Position>(entity);
    world.patch<ReentrantCopy>(entity, [](auto& value) { value.value += 3; });
    ReentrantCopy::on_copy = {};
    require(world.get<ReentrantCopy>(entity).value == 10 && world.revision() == before.revision + 1 &&
                world.revision<ReentrantCopy>(entity) == world.revision() && world.revision<Position>(entity) == position_revision &&
                !world.structure_changed_since(before),
            "A successful cached-pool patch must publish exactly one content revision after guarded draft preparation.");
    require(world.valid(world.create()), "The copy/callback guard must unwind after both failed and successful patches.");
}

void changed_queries() {
    World      world;
    auto const first = world.create();
    auto const second = world.create();
    world.set(first, Position{1, 2});
    world.set(second, Position{3, 4});
    world.set(first, Velocity{1});
    world.set(second, Velocity{1});
    auto const before = world.cursor();
    world.patch<Position>(first, [](Position& value) { ++value.x; });
    std::vector<Entity> visited;
    world.each_changed<Position, Velocity>(before, [&](Entity entity, Position const&, Velocity const&) { visited.push_back(entity); });
    require(visited == std::vector<Entity>{first}, "A changed join should include changes in any participating component.");
    world.patch<Velocity>(second, [](Velocity& value) { ++value.value; });
    visited.clear();
    world.each_changed<Velocity, Position>(before, [&](Entity entity, Velocity const&, Position const&) { visited.push_back(entity); });
    require(visited.size() == 2, "A changed join must detect modifications outside its smallest pool's component type.");
    auto const consumed = world.cursor();
    world.each_changed<Position>(consumed,
                                 [](Entity, Position const&) { throw std::runtime_error("An unchanged pool cannot yield rows."); });
    world.remove<Position>(first);
    world.each_changed<Position>(consumed, [](Entity, Position const&) {
        throw std::runtime_error("Dense relocation is not a surviving component content change.");
    });
    require(world.structure_changed_since(consumed) && world.changed_since<Position>(consumed),
            "Changed-row queries must be accompanied by observable removal/structure state.");
    visited.clear();
    world.each_changed<Position>(ChangeCursor{}, [&](Entity entity, Position const&) { visited.push_back(entity); });
    require(visited == std::vector<Entity>{second}, "An unknown epoch must publish every surviving component.");
    auto const start = world.cursor();
    world.patch<Velocity>(first, [](Velocity& value) { ++value.value; });
    bool saw_later_patch = false;
    world.each_changed<Velocity>(start, [&](Entity entity, Velocity const&) {
        if (entity == first) {
            world.patch<Velocity>(second, [](Velocity& value) { ++value.value; });
        } else if (entity == second) {
            saw_later_patch = true;
        }
    });
    require(saw_later_patch, "Views expose live data; earlier callbacks can affect later row revisions.");
}

void randomized_reference_model() {
    World world;
    struct Expected {
        Entity                  entity;
        std::optional<Position> position;
        std::optional<Velocity> velocity;
    };
    std::vector<Expected> expected;
    std::mt19937          random(0x54414a53U);
    for (int operation = 0; operation < 25000; ++operation) {
        auto const choice = random() % 7U;
        if (expected.empty() || choice == 0U) {
            expected.push_back({world.create(), {}, {}});
        } else {
            auto const index = random() % expected.size();
            auto&      entry = expected[index];
            if (choice == 1U) {
                auto const stale = entry.entity;
                world.destroy(stale);
                expected.erase(expected.begin() + static_cast<std::ptrdiff_t>(index));
                require(!world.valid(stale), "Random destroy left a valid stale handle.");
            } else if (choice == 2U || choice == 3U) {
                entry.position = Position{static_cast<int>(random() % 10000U), operation};
                world.set(entry.entity, *entry.position);
            } else if (choice == 4U) {
                entry.velocity = Velocity{operation};
                world.set(entry.entity, *entry.velocity);
            } else if (choice == 5U) {
                world.remove<Position>(entry.entity);
                entry.position.reset();
            } else {
                world.remove<Velocity>(entry.entity);
                entry.velocity.reset();
            }
        }
        if (operation % 101 != 0) {
            continue;
        }
        require(world.size() == expected.size(), "Randomized entity count differs from reference model.");
        std::unordered_map<Entity, Expected const*, EntityHash> model;
        for (auto const& entry : expected) {
            model.emplace(entry.entity, &entry);
            require(world.valid(entry.entity) && world.has<Position>(entry.entity) == entry.position.has_value() &&
                        world.has<Velocity>(entry.entity) == entry.velocity.has_value(),
                    "Randomized sparse membership differs from reference model.");
            if (entry.position) {
                require(world.get<Position>(entry.entity) == *entry.position, "Randomized dense value differs from reference model.");
            }
        }
        std::size_t joined = 0;
        world.each<Position, Velocity>([&](Entity entity, Position const& position, Velocity const& velocity) {
            auto const& entry = *model.at(entity);
            require(entry.position && entry.velocity && position == *entry.position && velocity.value == entry.velocity->value,
                    "Randomized joined query returned incorrect component rows.");
            ++joined;
        });
        require(joined == static_cast<std::size_t>(std::ranges::count_if(
                              expected, [](Expected const& entry) { return entry.position.has_value() && entry.velocity.has_value(); })),
                "Randomized joined query skipped or duplicated entities.");
    }
}

void deferred_commands() {
    World      world;
    auto const first = world.create();
    auto const second = world.create();
    world.set(first, Position{});
    world.set(second, Position{});
    CommandBuffer commands(world);
    world.each<Position>([&](Entity entity, Position const&) {
        commands.set(entity, Name{"Deferred"});
        if (entity == first) {
            commands.remove<Position>(entity);
        }
    });
    require(commands.size() == 3 && !world.has<Name>(first), "Enqueued commands must not mutate an active view.");
    commands.playback(world);
    require(commands.empty() && world.has<Name>(first) && !world.has<Position>(first),
            "Playback must apply and consume deferred commands.");
    auto const before = world.cursor();
    commands.set(first, Velocity{7});
    commands.defer([first](World& target) {
        target.remove<Name>(first);
        throw std::runtime_error("Rejected command");
    });
    commands.destroy(second);
    rejects<std::runtime_error>([&] { commands.playback(world); }, "Failed command playback must propagate the failure.");
    require(commands.size() == 3 && !world.has<Velocity>(first) && world.has<Name>(first) && world.valid(second) &&
                !world.changed_since(before) && !world.structure_changed_since(before),
            "A rejected group must preserve the entire queue, original components and both revisions.");
    commands.clear();
    commands.destroy(second);
    world.each<Name>([&](Entity, Name const&) {
        rejects<std::logic_error>([&] { commands.playback(world); }, "Playback during a view must fail before applying commands.");
    });
    require(world.valid(second), "Rejected playback cannot partially apply structural commands.");
    commands.playback(world);
    require(!world.valid(second), "Deferred destruction must expire the entity.");
    world.clear();
    rejects<std::invalid_argument>([&] { commands.playback(world); }, "Old command buffers cannot target a reset world.");

    auto const stale = world.create();
    world.destroy(stale);
    auto const    recycled = world.create();
    CommandBuffer stale_commands(world);
    stale_commands.set(stale, Position{99, 99});
    rejects<std::out_of_range>([&] { stale_commands.playback(world); }, "Deferred stale writes must fail after entity reuse.");
    require(world.valid(recycled) && !world.has<Position>(recycled) && stale_commands.size() == 1,
            "A failed stale command cannot mutate the replacement and must remain inspectable.");

    CommandBuffer reset_commands(world);
    reset_commands.defer([](World& target) { target.clear(); });
    rejects<std::invalid_argument>([&] { reset_commands.playback(world); },
                                   "A final command cannot silently replace its bound world lifetime.");
    require(world.valid(recycled) && reset_commands.size() == 1, "A rejected reset must preserve the original lifetime.");
}
} // namespace

TEST(EcsCore, HandlesAndWorldLifetimes) { handles_and_world_lifetimes(); }

TEST(EcsCore, PoolQueriesAndRevisions) { pool_queries_and_revisions(); }

TEST(EcsCore, QueryMutationsAndExceptionSafety) { query_mutations_and_exception_safety(); }

TEST(EcsCore, PatchDraftCopyReentrancy) { patch_draft_copy_reentrancy(); }

TEST(EcsCore, ChangedQueries) { changed_queries(); }

TEST(EcsCore, RandomizedReferenceModel) { randomized_reference_model(); }

TEST(EcsCore, DeferredCommands) { deferred_commands(); }

TEST(EcsCore, StaleSuffixCannotPublishADestroyOrAComponentEdit) {
    World      world;
    auto const victim = world.create();
    auto const survivor = world.create();
    world.set(survivor, Position{1, 2});
    auto const    baseline = world.cursor();
    CommandBuffer batch(world);
    batch.destroy(victim);
    batch.set(survivor, Position{3, 4});
    batch.set(victim, Name{"Expired"});
    for (int attempt = 0; attempt < 2; ++attempt) {
        EXPECT_THROW(batch.playback(world), std::out_of_range);
        EXPECT_EQ(batch.size(), 3U);
        EXPECT_TRUE(world.valid(victim));
        EXPECT_EQ(world.get<Position>(survivor), (Position{1, 2}));
        EXPECT_FALSE(world.changed_since(baseline));
        EXPECT_FALSE(world.structure_changed_since(baseline));
    }
}

TEST(EcsCore, BatchReadsItsWritesWhileObserversSeeOnlyThePriorPublication) {
    World      world;
    auto const id = world.create();
    world.set(id, Position{1, 2});
    CommandBuffer batch(world);
    batch.set(id, Position{3, 4});
    batch.defer([&](World& draft) {
        EXPECT_EQ(draft.get<Position>(id), (Position{3, 4}));
        EXPECT_EQ(world.get<Position>(id), (Position{1, 2}));
        EXPECT_THROW(world.destroy(id), std::logic_error);
    });
    batch.playback(world);
    EXPECT_TRUE(batch.empty());
    EXPECT_EQ(world.get<Position>(id), (Position{3, 4}));
}

TEST(EcsCore, FailedBatchCannotLeakAHandleThatBecomesValidLater) {
    World         world;
    CommandBuffer batch(world);
    Entity        leaked{};
    batch.defer([&](World& draft) {
        leaked = draft.create();
        throw std::runtime_error("Reject creation");
    });
    EXPECT_THROW(batch.playback(world), std::logic_error);
    EXPECT_FALSE(leaked);
    EXPECT_TRUE(world.empty());
    static_cast<void>(world.create());
    EXPECT_FALSE(world.valid(leaked));
}

TEST(EcsCore, FailedStagingCanRetryAfterComponentCopyRecovers) {
    World      world;
    auto const id = world.create();
    world.set(id, ThrowingCopy{"Keep"});
    CommandBuffer batch(world);
    batch.destroy(id);
    auto const before = world.cursor();
    ThrowingCopy::fail = true;
    EXPECT_THROW(batch.playback(world), std::runtime_error);
    ThrowingCopy::fail = false;
    EXPECT_EQ(world.get<ThrowingCopy>(id).value, "Keep");
    EXPECT_FALSE(world.changed_since(before));
    ASSERT_EQ(batch.size(), 1U);
    batch.playback(world);
    EXPECT_FALSE(world.valid(id));
    EXPECT_TRUE(batch.empty());
}
