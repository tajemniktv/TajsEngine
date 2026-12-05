#pragma once

#include "engine/ui/tajs_ui.h"

#include <windows.h>
#include <memory>

namespace tajs::platform
    {
    // Providers consume immutable snapshots. UI Automation actions re-enter the
    // editor through the owning window's message loop.
    class UiAutomation
        {
        public:
            static constexpr UINT action_message = WM_APP + 71;
            explicit              UiAutomation(HWND window);
            ~UiAutomation();
            UiAutomation(const UiAutomation &)             = delete;
            UiAutomation & operator=(const UiAutomation &) = delete;

            bool    requested() const;
            LRESULT object(WPARAM wparam, LPARAM lparam, ui::Tree & tree);
            void    publish(const ui::Tree & tree);
            void    perform_pending(ui::Tree & tree);
            void    detach();

            struct State;

        private:
            std::shared_ptr <State> state_;
        };
    } // namespace tajs::platform
