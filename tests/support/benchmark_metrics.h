#pragma once

#include "engine/graphics/diagnostics/pipeline_statistics.h"
#include "thirdparty/nlohmann/json.hpp"

namespace tajs::renderer {
class Renderer;
struct CompletedRenderFrame;
} // namespace tajs::renderer

namespace tajs::test::benchmark {
[[nodiscard]] nlohmann::json hardware(graphics::Device& device);
[[nodiscard]] nlohmann::json memory(graphics::Device& device);
[[nodiscard]] nlohmann::json settings(renderer::CompletedRenderFrame const& frame);
// Call after submission retirement and collect_diagnostics(), outside the
// frame clock. Only diagnostic replays may read back surface and light data.
[[nodiscard]] nlohmann::json metrics(renderer::Renderer& view, bool diagnostic);

class DiagnosticPrimitives : private graphics::PipelineStatistics {
    using PipelineStatistics = graphics::PipelineStatistics;

public:
    using PipelineStatistics::PipelineStatistics;
    using PipelineStatistics::begin;
    using PipelineStatistics::end;
    [[nodiscard]] nlohmann::json read() const;
};
} // namespace tajs::test::benchmark
