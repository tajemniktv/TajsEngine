#include "editor/navigation_job.h"

#include "engine/scene/navigation.h"

#include <chrono>
#include <stdexcept>
#include <utility>

namespace tajs::editor {
NavigationJob::NavigationJob(NavigationInputs source, bool save) : inputs(std::move(source)), bake(save) {
    if (!inputs.document || !inputs.document->navigation || !inputs.catalog) {
        throw std::invalid_argument("Set navigation bounds first.");
    }
    result_ = std::async(std::launch::async,
                         [level = *inputs.document, database = inputs.catalog, save, stop = cancellation_.get_token()]() mutable {
                             auto const surface = save ? scene::ensure_navigation(level, *database, stop)
                                                       : scene::bake_navigation(level, *database, *level.navigation, stop);
                             if (save) {
                                 return NavigationJobResult{.document = std::move(level)};
                             }
                             return NavigationJobResult{.samples = surface.sample_positions(4800U), .sample_count = surface.sample_count()};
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
    if (canceled()) {
        result_.wait();
        result_ = {};
        return std::nullopt;
    }
    return result_.get();
}
} // namespace tajs::editor
