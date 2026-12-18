#pragma once
#include "engine/renderer/geometry/geometry_contract.h"
#include "engine/scene/particles.h"
#include <algorithm>
#include <vector>

namespace tajs::renderer {
struct GeometryInventory {
    struct Entry {
        GeometryContract contract;
        std::size_t      count;
    };
    std::vector<Entry> sources;

    explicit GeometryInventory(scene::RenderWorldSnapshot const& world) {
        auto add = [&](GeometryContract contract, std::size_t count) {
            auto entry = std::ranges::find(sources, contract, &Entry::contract);
            if (entry == sources.end())
                sources.push_back({contract, count});
            else
                entry->count += count;
        };
        for (auto const& row : world.sections)
            add(geometry_contract(row), 1);
        if (world.particle_batch && world.particle_batch->count)
            add(generated_particle_contract(world.particle_batch->prototype), world.particle_batch->count);
    }
};
} // namespace tajs::renderer
