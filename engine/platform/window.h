#pragma once

#include "engine/ui/tajs_ui.h"

#include <windows.h>

#include <array>
#include <filesystem>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace tajs::platform
    {
    enum class PointerPhase { Press, Drag, Release, Cancel };

    struct PointerEvent
        {
        PointerPhase phase;
        POINT        point;
        };

    class Window
        {
        public:
            explicit Window(HMENU menu);
            ~Window();
            Window(Window const &)             = delete;
            Window & operator=(Window const &) = delete;

            [[nodiscard]] HWND handle() const { return window_; }
            void show(bool activate = true) const;
            using Handler = std::function <std::optional <LRESULT>(UINT, WPARAM, LPARAM)>;
            void set_handler(Handler handler);
            using PointTest  = std::function <bool(POINT)>;
            using UiHandler  = std::function <bool(ui::InputEvent const &)>;
            using CaretQuery = std::function <std::optional <ui::Rect>()>;
            void                       use_client_caption(PointTest draggable, PointTest maximize_button);
            void                       set_ui_input(UiHandler input, PointTest scene_hit, CaretQuery caret);
            void                       set_ui_capture(bool capture);
            void                       set_scene_region(RECT const region) { scene_region_ = region; }
            void                       focus_scene() { scene_focused_ = true; }
            void                       set_shortcuts(std::span <ACCEL> shortcuts);
            [[nodiscard]] bool         poll() const;
            bool                       take_key(unsigned key);
            bool                       take_redraw();
            [[nodiscard]] bool         down(int key) const;
            POINT                      take_mouse_delta();
            std::vector <PointerEvent> take_pointer_events();
            [[nodiscard]] SIZE         viewport_size() const;
            [[nodiscard]] SIZE         client_size() const;
            [[nodiscard]] float        dpi_scale() const;
            void                       title(std::wstring const & text) const;
            [[nodiscard]] std::filesystem::path select_scene() const;
            [[nodiscard]] std::filesystem::path select_mesh_asset() const;
            [[nodiscard]] std::filesystem::path select_material_texture() const;
            static void                         wait_for_events(DWORD timeout = INFINITE);
            [[nodiscard]] std::filesystem::path select_scene_destination(std::wstring const & filename) const;
            [[nodiscard]] std::filesystem::path select_project_destination(std::wstring const & filename) const;
            [[nodiscard]] std::filesystem::path select_environment() const;
            [[nodiscard]] std::filesystem::path select_capture(std::wstring const & filename) const;

        private:
            std::filesystem::path   file_dialog(
                    bool                 save,
                    wchar_t const *      filter,
                    wchar_t const *      extension,
                    std::wstring const & filename
                    ) const;
            static LRESULT CALLBACK procedure(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam);
            LRESULT                 on_message(UINT message, WPARAM wparam, LPARAM lparam);
            void                    begin_mouse_look(POINT position);
            void                    end_mouse_look();
            void                    read_raw_mouse(HRAWINPUT handle);
            void                    add_mouse_delta(POINT delta);
            void                    cancel_pointer_interaction();
            std::optional <LRESULT> input_message(UINT message, WPARAM wparam, LPARAM lparam);

            HWND                       window_ = nullptr;
            PointTest                  caption_drag_;
            PointTest                  caption_maximize_;
            Handler                    handler_;
            UiHandler                  ui_input_;
            PointTest                  scene_hit_;
            CaretQuery                 caret_;
            RECT                       scene_region_{};
            HACCEL                     shortcuts_ = nullptr;
            std::array <bool, 256>     pressed_{};
            std::vector <PointerEvent> pointer_events_;
            POINT                      mouse_{}, mouse_delta_{};

            struct AbsoluteMouseSample
                {
                HANDLE device;
                POINT  position;
                };

            std::optional <AbsoluteMouseSample> absolute_mouse_;
            bool                                raw_mouse_registered_ = false;
            bool                                looking_              = false;
            bool                                dragging_             = false;
            bool                                ui_capture_           = false;
            bool                                track_mouse_          = false;
            bool                                scene_focused_        = true;
            bool                                redraw_               = true;
            bool                                ime_composing_        = false;
            wchar_t                             lead_surrogate_       = 0;
        };
    } // namespace tajs::platform
