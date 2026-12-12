#pragma once

#include <windows.h>

#include <cstdint>
#include <filesystem>
#include <memory>

namespace tajs::renderer {
class RenderResources;
}

namespace tajs::runtime {
class PlaySession;
}

namespace tajs::application {
// Blocks until the play window closes or reaches the optional frame limit.
// The caller owns the session, the idle recording context, and any owner modality.
std::uint64_t run_play_window(runtime::PlaySession& session, std::filesystem::path const& assets,
                              std::shared_ptr<renderer::RenderResources> const& resources, HWND owner = nullptr, unsigned frame_limit = 0);
} // namespace tajs::application
