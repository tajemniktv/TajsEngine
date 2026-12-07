#include "engine/scene/authoring.h"
#include "engine/scene/native_level.h"
#include "engine/scene/primitive_authoring.h"
#include "engine/scene/render_world.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <utility>
#include <vector>

namespace {
using namespace tajs;
using namespace tajs::scene;

void require(bool condition, char const* message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

bool near(float first, float second) { return std::abs(first - second) < .0001F; }

std::vector<std::pair<EntityId, unsigned>> sections(RenderWorldSnapshot const& world) {
    std::vector<std::pair<EntityId, unsigned>> result;
    for (auto const& section : world.sections) {
        result.emplace_back(section.id, section.primitive);
    }
    return result;
}

std::vector<EntityId> lights(RenderWorldSnapshot const& world) {
    std::vector<EntityId> result;
    for (auto const& light : world.local_lights) {
        result.push_back(light.entity);
    }
    return result;
}

struct Fixture {
    assets::AssetDatabase   database;
    LevelDocument           document = create_default_level();
    std::array<EntityId, 3> meshes{};
    std::array<EntityId, 3> lights{};

    Fixture() {
        auto const mesh = ensure_primitive_asset(database, assets::PrimitiveKind::Box);
        for (std::size_t index = 0; index < meshes.size(); ++index) {
            auto const x = static_cast<float>(index + 1U);
            meshes[index] = place_mesh(document, mesh, "Box", {x, 0, 0});
            lights[index] = create_entity(document, database, EntityTemplate::PointLight, {x, 3, 0});
            document.patch<LightComponent>(
                lights[index], [index](LightComponent& light) { light.properties.intensity = static_cast<float>(100U + index); });
        }
    }
};

void publication_order_survives_pool_relocation() {
    Fixture    fixture;
    auto&      document = fixture.document;
    auto const original = extract_render_world(document, fixture.database);
    require(original.sections.size() == fixture.meshes.size() && original.local_lights.size() == fixture.lights.size(),
            "The integration fixture requires one section per primitive and three local lights.");

    auto const first_mesh = document.get<StaticMeshComponent>(fixture.meshes.front());
    auto const first_light = document.get<LightComponent>(fixture.lights.front());
    auto const mesh_handle = document.handle(fixture.meshes.front());
    auto const light_handle = document.handle(fixture.lights.front());
    document.remove<StaticMeshComponent>(fixture.meshes.front());
    document.remove<LightComponent>(fixture.lights.front());
    auto const removed = extract_render_world(document, fixture.database);
    require(removed.sections.size() == 2 && removed.local_lights.size() == 2,
            "Removed components must disappear from renderer publication immediately.");
    document.set(fixture.meshes.front(), first_mesh);
    document.set(fixture.lights.front(), first_light);
    require(document.handle(fixture.meshes.front()) == mesh_handle && document.handle(fixture.lights.front()) == light_handle,
            "Component removal and reattachment must preserve entity identity.");
    auto const relocated = extract_render_world(document, fixture.database);
    require(sections(relocated) == sections(original) && lights(relocated) == lights(original),
            "GPU publication order must not depend on sparse-pool swap/pop or reattachment history.");

    auto const source = encode_native_level({assets::new_asset_id(), "ECS publication", 1, document});
    auto       reopened = decode_native_level(source).document;
    auto const restored = extract_render_world(reopened, fixture.database);
    require(std::ranges::equal(reopened.entities(), document.entities()) && sections(restored) == sections(relocated) &&
                lights(restored) == lights(relocated),
            "Reopening an equivalent saved level must preserve publication membership and order.");
    require(!reopened.registry().valid(mesh_handle) && reopened.handle(fixture.meshes.front()).world != mesh_handle.world,
            "Persistence must retain durable entity IDs while creating a distinct runtime world lifetime.");
    for (std::size_t index = 0; index < fixture.meshes.size(); ++index) {
        require(near(restored.sections[index].transform._41, static_cast<float>(index + 1U)) &&
                    near(restored.local_lights[index].properties.intensity, static_cast<float>(100U + index)),
                "Pool relocation and reopening must not associate a component with another entity's data.");
    }

    std::vector<EntityId> order(document.entities().begin(), document.entities().end());
    std::ranges::reverse(order);
    document.reorder(order);
    auto const reordered = extract_render_world(document, fixture.database);
    auto       expected_sections = sections(original);
    auto       expected_lights = lights(original);
    std::ranges::reverse(expected_sections);
    std::ranges::reverse(expected_lights);
    require(sections(reordered) == expected_sections && lights(reordered) == expected_lights,
            "Explicit document order must determine publication order independently of dense component order.");
}

void independent_world_publications() {
    Fixture    fixture;
    auto const source_cursor = fixture.document.registry().cursor();
    auto const source_handle = fixture.document.handle(fixture.meshes.front());
    auto       simulation = fixture.document;
    auto       preview = fixture.document;
    require(!simulation.registry().valid(source_handle) && !preview.registry().valid(source_handle),
            "Editor, simulation, and preview worlds must reject each other's runtime handles.");

    apply_property_edit(simulation, {fixture.meshes.front(), "transform.position.x", "27"});
    apply_property_edit(simulation, {fixture.lights.front(), "light.intensity", "333"});
    preview.remove<LightComponent>(fixture.lights.front());
    auto const simulated = extract_render_world(simulation, fixture.database);
    auto const previewed = extract_render_world(preview, fixture.database);
    auto const authored = extract_render_world(fixture.document, fixture.database);
    require(near(simulated.sections.front().transform._41, 27) && near(simulated.local_lights.front().properties.intensity, 333),
            "Simulation component edits must reach its own renderer snapshot.");
    require(near(authored.sections.front().transform._41, 1) && near(authored.local_lights.front().properties.intensity, 100) &&
                authored.local_lights.size() == 3 && previewed.local_lights.size() == 2,
            "Simulation and preview edits must not leak into the authored ECS world.");
    require(!fixture.document.registry().changed_since(source_cursor),
            "Read-only publication and cloning must not mark authored data dirty.");

    simulation.erase(fixture.meshes.front());
    require(simulated.sections.front().mesh != nullptr && near(simulated.sections.front().transform._41, 27),
            "Published render snapshots must retain their geometry and values after the live entity is removed.");
}
} // namespace

int main() {
    try {
        publication_order_survives_pool_relocation();
        independent_world_publications();
        std::cout << "TajsECS scene publication integration passed.\n";
        return 0;
    } catch (std::exception const& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
