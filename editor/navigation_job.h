#pragma once

#include "engine/assets/asset_database.h"
#include "engine/core/background_request.h"
#include "engine/scene/document.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <future>
#include <memory>
#include <optional>
#include <vector>

namespace tajs::scene {
class NavigationMesh;
}

namespace tajs::editor {
struct NavigationInputs {
    std::uint64_t                                view = 0, generation = 0;
    std::shared_ptr<scene::SceneDocument const>  document{};
    std::shared_ptr<assets::AssetDatabase const> catalog{};
    bool operator==(NavigationInputs const&) const = default;
};

struct NavigationJobResult {
    std::optional<scene::SceneDocument>           document{};
    std::vector<DirectX::XMFLOAT3>                samples{};
    std::size_t                                   sample_count = 0;
    std::vector<std::array<DirectX::XMFLOAT3, 2>> edges{};
    std::shared_ptr<scene::NavigationMesh const>  preview_mesh{};
    bool                                          tile_failed = false;
};

// One editor-thread owner. The worker cannot reach the project, UI or renderer.
// The owner drains or destroys the job before admitting another build.
class NavigationJob {
public:
    NavigationJob(NavigationInputs inputs, bool bake, std::shared_ptr<scene::NavigationMesh const> previous = {});
    ~NavigationJob();
    NavigationJob(NavigationJob const&) = delete;
    NavigationJob& operator=(NavigationJob const&) = delete;

    // A canceled worker still occupies the slot until the owner drains it.
    static void submit(std::unique_ptr<NavigationJob>& slot, NavigationInputs inputs, bool bake,
                       std::shared_ptr<scene::NavigationMesh const> previous = {});
    void cancel() { request_.cancel(); }
    [[nodiscard]] bool canceled() const { return request_.canceled(); }
    [[nodiscard]] core::BackgroundTiming const& timing() const { return timing_; }
    // Polling invalidates a job immediately, even if a later Undo restores the previous snapshots.
    [[nodiscard]] bool ready(NavigationInputs const& current);
    // Waits for completion. Call only when ready in the editor event loop.
    [[nodiscard]] std::optional<NavigationJobResult> take(NavigationInputs const& current);

    NavigationInputs const inputs;
    bool const             bake;

private:
    core::BackgroundRequest                                      request_{sizeof(NavigationInputs) + sizeof(bool)};
    core::BackgroundTiming                                       timing_{};
    std::future<core::BackgroundCompletion<NavigationJobResult>> result_;
};
} // namespace tajs::editor
