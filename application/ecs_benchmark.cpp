#include "application/commands.h"
#include "engine/assets/primitive_mesh.h"
#include "engine/ecs/world.h"
#include "engine/scene/render_world.h"

#include <charconv>
#include <chrono>
#include <iomanip>
#include <iostream>
#include <string_view>

namespace {
using namespace tajs::ecs;
using Clock = std::chrono::steady_clock;
struct Transform {
    double x = 0;
    double y = 0;
    double z = 0;
};
struct Velocity {
    double x = 1;
    double y = .5;
    double z = .25;
};
struct Mesh {
    std::uint64_t asset = 0;
};

double elapsed_ms(Clock::time_point start) { return std::chrono::duration<double, std::milli>(Clock::now() - start).count(); }

std::size_t argument(std::wstring_view text) {
    if (text.find_first_not_of(L"0123456789") != std::wstring_view::npos) {
        throw std::invalid_argument("Benchmark arguments must be positive integers no larger than 10000000.");
    }
    std::string const input(text.begin(), text.end());
    std::size_t       value = 0;
    auto const [end, error] = std::from_chars(input.data(), input.data() + input.size(), value);
    if (error != std::errc{} || end != input.data() + input.size() || value == 0 || value > 10000000U) {
        throw std::invalid_argument("Benchmark arguments must be positive integers no larger than 10000000.");
    }
    return value;
}

void row(std::string_view operation, std::size_t entities, unsigned changed_percent, std::size_t iterations, double milliseconds,
         double checksum) {
    std::cout << operation << ',' << entities << ',' << changed_percent << ',' << iterations << ',' << std::fixed << std::setprecision(6)
              << milliseconds << ',' << checksum << '\n';
}

void benchmark(std::size_t count, std::size_t iterations) {
    World               world;
    std::vector<Entity> entities;
    entities.reserve(count);
    world.reserve(count);
    world.reserve<Transform>(count);
    world.reserve<Velocity>(count / 10U + 1U);
    world.reserve<Mesh>(count / 4U + 1U);
    auto start = Clock::now();
    for (std::size_t index = 0; index < count; ++index) {
        auto const entity = world.create();
        world.set(entity, Transform{static_cast<double>(index), 0, 0});
        if (index % 10U == 0U) {
            world.set(entity, Velocity{});
        }
        if (index % 4U == 0U) {
            world.set(entity, Mesh{index % 127U});
        }
        entities.push_back(entity);
    }
    row("spawn_reserved", count, 0, 1, elapsed_ms(start), static_cast<double>(world.size()));

    double checksum = 0;
    start = Clock::now();
    for (std::size_t iteration = 0; iteration < iterations; ++iteration) {
        world.each<Transform, Velocity>(
            [&](Entity, Transform const& transform, Velocity const& velocity) { checksum += transform.x + velocity.x; });
    }
    row("joined_query", count, 0, iterations, elapsed_ms(start) / static_cast<double>(iterations), checksum);

    for (auto const density : {0U, 1U, 10U, 100U}) {
        double patch_time = 0;
        double extraction_time = 0;
        double changed_query_time = 0;
        double changed_checksum = 0;
        checksum = 0;
        for (std::size_t iteration = 0; iteration < iterations; ++iteration) {
            auto const consumer = world.cursor();
            auto const step = density == 0U ? count + 1U : 100U / density;
            start = Clock::now();
            if (density != 0U) {
                for (std::size_t index = 0; index < count; index += step) {
                    world.patch<Transform>(entities[index], [](Transform& transform) { transform.x += .125; });
                }
            }
            patch_time += elapsed_ms(start);
            start = Clock::now();
            // A type-level revision skips completely static pools. For a changed pool,
            // this baseline intentionally scans its rows and filters row revisions.
            // No dirty-list or segmented-storage speedup is claimed by this benchmark.
            if (world.changed_since<Transform>(consumer)) {
                world.each<Transform>([&](Entity entity, Transform const& transform) {
                    if (world.revision<Transform>(entity) > consumer.revision) {
                        checksum += transform.x;
                    }
                });
            }
            extraction_time += elapsed_ms(start);
            start = Clock::now();
            world.each_changed<Transform>(consumer, [&](Entity, Transform const& transform) { changed_checksum += transform.x; });
            changed_query_time += elapsed_ms(start);
        }
        if (checksum != changed_checksum) {
            throw std::runtime_error("Changed queries and reference revision scans disagree.");
        }
        row("tracked_patch", count, density, iterations, patch_time / static_cast<double>(iterations), checksum);
        row("changed_rows_scan", count, density, iterations, extraction_time / static_cast<double>(iterations), checksum);
        row("changed_rows_query", count, density, iterations, changed_query_time / static_cast<double>(iterations), changed_checksum);
    }

    start = Clock::now();
    World clone(world);
    row("world_clone", count, 0, 1, elapsed_ms(start), static_cast<double>(clone.size()));
    start = Clock::now();
    for (std::size_t index = 0; index < count; index += 3U) {
        world.destroy(entities[index]);
    }
    row("destroy_third", count, 0, 1, elapsed_ms(start), static_cast<double>(world.size()));
}

void benchmark_scene(std::size_t count, std::size_t iterations) {
    using namespace tajs;
    assets::AssetDatabase database;
    auto const            material = database.create("Benchmark material", assets::MaterialAsset{});
    auto const            mesh = database.create(
        "Benchmark mesh",
        assets::StaticMeshAsset{.primitives = {{.mesh = assets::primitive_mesh(assets::PrimitiveKind::Box)}},
                                .slots = {{.name = "Benchmark surface", .material = material, .id = {}, .source_key = {}}}});
    scene::SceneDocument document;
    document.reserve(count);
    constexpr std::size_t        edit_stride = 100U;
    std::vector<scene::EntityId> edited;
    scene::EntityId              parent = 0;
    std::size_t                  mesh_count = 0;
    for (std::size_t index = 0; index < count; ++index) {
        scene::EntityRecord record{.name = "Benchmark scene entity " + std::to_string(index),
                                   .position = {static_cast<float>(index % 32U), 0.F, static_cast<float>(index / 32U)},
                                   .id = static_cast<scene::EntityId>(index + 1U),
                                   .parent = index % 32U == 0U ? 0 : parent};
        auto const          id = document.insert(std::move(record));
        if (index % 32U == 0U) {
            parent = id;
        }
        if (index % 4U == 0U) {
            document.set(id, scene::StaticMeshComponent{.mesh = mesh});
            ++mesh_count;
        }
        if (index % edit_stride == 0U) {
            scene::set_material_slot(document, id, "Benchmark surface", material);
            document.set(id, scene::VisibilityComponent{});
            document.set(id, scene::ColliderComponent{});
            edited.push_back(id);
        }
    }

    auto const  warmup = scene::extract_render_world(document, database);
    double      edit_ms = 0;
    double      extraction_ms = 0;
    double      checksum = 0;
    Revision    revisions = 0;
    std::size_t changed_meshes = 0;
    std::size_t changed_visibility = 0;
    std::size_t changed_colliders = 0;
    auto const  evaluations = document.transform_system().evaluation_count();
    auto const& registry = document.registry();
    for (std::size_t iteration = 0; iteration < iterations; ++iteration) {
        auto const cursor = registry.cursor();
        auto       start = Clock::now();
        for (auto const id : edited) {
            auto record = document.record(id);
            record.position.x += .125F;
            document.replace(std::move(record));
        }
        edit_ms += elapsed_ms(start);
        revisions += registry.revision() - cursor.revision;

        start = Clock::now();
        auto const snapshot = scene::extract_render_world(document, database);
        extraction_ms += elapsed_ms(start);
        auto const expected_x = warmup.sections.front().transform._41 + .125F * static_cast<float>(iteration + 1U);
        if (snapshot.sections.size() != mesh_count || snapshot.sections.front().transform._41 != expected_x) {
            throw std::runtime_error("Scene extraction did not publish the edited mesh transform.");
        }
        for (auto const& section : snapshot.sections) {
            checksum += section.transform._41;
        }
        registry.each_changed<scene::StaticMeshComponent>(cursor, [&](Entity, auto const&) { ++changed_meshes; });
        registry.each_changed<scene::VisibilityComponent>(cursor, [&](Entity, auto const&) { ++changed_visibility; });
        registry.each_changed<scene::ColliderComponent>(cursor, [&](Entity, auto const&) { ++changed_colliders; });
    }
    auto const frames = static_cast<double>(iterations);
    std::cout << "entities,edits_per_iteration,iterations,edit_ms_per_iteration,extract_ms_per_iteration,"
                 "world_revisions,changed_mesh_rows,changed_visibility_rows,changed_collider_rows,transform_evaluations,checksum\n"
              << count << ',' << edited.size() << ',' << iterations << ',' << std::fixed << std::setprecision(6) << edit_ms / frames << ','
              << extraction_ms / frames << ',' << revisions << ',' << changed_meshes << ',' << changed_visibility << ','
              << changed_colliders << ',' << document.transform_system().evaluation_count() - evaluations << ',' << checksum << '\n';
}
} // namespace

int tajs::application::run_ecs_benchmark(int argc, wchar_t** argv) {
    try {
        bool const scene = argc > 1 && std::wstring_view(argv[1]) == L"--scene";
        int const  first_argument = scene ? 2 : 1;
        if (argc > first_argument + 2) {
            throw std::invalid_argument("Usage: TajsEngine --benchmark-ecs [--scene] [entity-count] [iterations]");
        }
        auto const iterations = argc > first_argument + 1 ? argument(argv[first_argument + 1]) : 10U;
        if (scene) {
            benchmark_scene(argc > first_argument ? argument(argv[first_argument]) : 10000U, iterations);
            return 0;
        }
        std::cout << "operation,entities,changed_percent,iterations,milliseconds,checksum\n";
        if (argc > 1) {
            benchmark(argument(argv[1]), iterations);
        } else {
            benchmark(10000, iterations);
            benchmark(100000, iterations);
        }
        return 0;
    } catch (std::exception const& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
