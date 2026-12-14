#include "engine/core/tasks.h"
#include "editor/navigation_job.h"

#include "engine/scene/navigation.h"
#include "engine/scene/navigation_mesh.h"
#include "engine/scene/scene_instances.h"

#include <chrono>
#include <stdexcept>
#include <utility>

namespace tajs::editor {
void NavigationJob::submit(std::unique_ptr<NavigationJob>& slot, NavigationInputs inputs, bool bake) {
    if (slot) {
        throw std::invalid_argument("A navigation build is already running.");
    }
    slot = std::make_unique<NavigationJob>(std::move(inputs), bake);
}

NavigationJob::NavigationJob(NavigationInputs source, bool save) : inputs(std::move(source)), bake(save) {
    if (!inputs.document || !inputs.document->navigation || !inputs.catalog) {
        throw std::invalid_argument("Set navigation bounds first.");
    }
    // Even const graph validation touches ECS query guards and transform caches.
    // Detach linked source graphs on the owner too, before handing off the work.
    auto snapshot = scene::instantiate_scene(*inputs.document, *inputs.catalog);
    result_ = core::async(
        core::Priority::Interactive, [level = std::move(snapshot), database = inputs.catalog, save, request = request_]() mutable {
            return request.run([&](std::stop_token stop) {
                if (save) {
                    static_cast<void>(scene::ensure_navigation(level, *database, stop));
                    return NavigationJobResult{.document = std::move(level)};
                }
                auto const          surface = scene::bake_navigation(level, *database, *level.navigation, stop);
                NavigationJobResult result{.samples = surface.sample_positions(4800U), .sample_count = surface.sample_count()};
                if (!stop.stop_requested()) {
                    try {
                        result.edges = scene::NavigationMesh(surface, {}, scene::NavigationBackend::RecastPrototype).recast_edges(4800);
                    } catch (std::runtime_error const&) {
                        result.tile_failed = true;
                    }
                }
                return result;
            });
        });
}

NavigationJob::~NavigationJob() {
    if (result_.valid()) {
        cancel();
        result_.wait();
    }
}

bool NavigationJob::ready(NavigationInputs const& current) {
    if (!result_.valid()) {
        throw std::logic_error("Navigation result was already consumed.");
    }
    if (current != inputs) {
        cancel();
    }
    return result_.wait_for(std::chrono::seconds::zero()) == std::future_status::ready;
}

std::optional<NavigationJobResult> NavigationJob::take(NavigationInputs const& current) {
    if (!result_.valid()) {
        throw std::logic_error("Navigation result was already consumed.");
    }
    if (current != inputs) {
        cancel();
    }
    auto result = result_.get().take(timing_);
    if (result && result->document && result->document->scene_projection) {
        // A bake is an edit to the authored Scene, never a request to flatten it.
        auto baked = std::move(result->document->navigation->bake);
        result->document.emplace(*inputs.document);
        result->document->navigation->bake = std::move(baked);
    }
    return result;
}
} // namespace tajs::editor
