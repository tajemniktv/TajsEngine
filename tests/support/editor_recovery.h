#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string_view>

namespace tajs::scene {
class ProjectAuthoringSession;
}
namespace tajs::graphics {
class Device;
}
namespace tajs::test {
// Drive a real editor session without a modal desktop prompt or a process restart.
struct RecoveryProbe {
    std::function<bool(scene::ProjectAuthoringSession&, std::uint64_t, std::uint64_t)> presented;
    std::function<void(graphics::Device&)>                                             inject;
    std::function<void()>                                                              before_recreate;
    std::function<void(scene::ProjectAuthoringSession&, std::wstring_view)>            prompt;
    bool                                                                               saved = false;
};
void run_recovery_editor(std::filesystem::path const& shaders, std::filesystem::path const& project, RecoveryProbe& probe);
}
