#pragma once

#include "engine/ui/tajs_ui.h"
#include "engine/ui/text_layout.h"
#include "engine/ui/d3d12_compositor.h"
#include "editor/workspace.h"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace tajs::editor
    {
    struct UiScriptState
        {
        std::uint64_t        presented    = 0;
        std::uint64_t        scene_frames = 0;
        unsigned             path_samples = 0;
        Workspace::Profile   workspace;
        ui::TextLayoutStats  text;
        ui::CompositionStats composition;
        };

    // A synchronous local test harness. The host owns event dispatch and only
    // advances the script after a new window frame has been presented.
    class UiScript
        {
        public:
            using Clock = std::chrono::steady_clock;

            explicit                  UiScript(std::filesystem::path const & path, std::ostream & output = std::cout);
            bool                      done() const { return position_ == commands_ . size(); }
            bool                      waiting_for_frame(std::uint64_t presented) const { return !done() && presented <= last_presented_; }
            std::chrono::milliseconds delay_remaining(Clock::time_point now = Clock::now()) const;
            bool                      step(ui::Tree & tree, UiScriptState const & state, Clock::time_point now = Clock::now());

        private:
            enum class Operation { Snapshot, Perform, Assert, AssertMissing, Remember, AssertState, Wait };

            struct Command
                {
                Operation                 operation;
                std::size_t               line;
                std::vector <std::string> fields;
                };

            [[noreturn]] void fail(std::size_t line, std::string_view message) const;
            void              execute(Command const & command, ui::Tree & tree, UiScriptState const & state, Clock::time_point now);
            void              report(
                    std::string_view      operation,
                    Command const &       command,
                    UiScriptState const & state,
                    std::string_view      extra = {}
                    ) const;

            std::ostream &                                      output_;
            std::string                                         source_;
            std::vector <Command>                               commands_;
            std::map <std::string, std::uint64_t, std::less <>> variables_;
            std::size_t                                         position_       = 0;
            std::uint64_t                                       last_presented_ = 0;
            Clock::time_point                                   resume_at_{};
        };
    } // namespace tajs::editor
