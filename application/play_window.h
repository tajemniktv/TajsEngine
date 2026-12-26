#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>

namespace tajs::renderer {
class RenderResources;
}

namespace tajs::runtime {
class PlayPreview;
}

namespace tajs::application {
// The standalone player runs until the window closes or reaches the frame limit.
std::uint64_t run_play_window(runtime::PlayPreview preview, std::filesystem::path const& assets,
                              std::shared_ptr<renderer::RenderResources> const& resources, unsigned frame_limit = 0);
} // namespace tajs::application
