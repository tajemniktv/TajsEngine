#pragma once

#include "engine/ui/tajs_ui.h"

namespace tajs::editor {
inline constexpr ui::Theme editor_theme{.canvas = ui::rgb(0x191a29U),
                                        .chrome = ui::rgb(0x202132U),
                                        .panel = ui::rgb(0x242637U),
                                        .field = ui::rgb(0x2e3044U),
                                        .border = ui::rgb(0x3c3e55U),
                                        .selection = ui::rgb(0x4a3c65U),
                                        .text = ui::rgb(0xe2e7faU),
                                        .muted = ui::rgb(0xaeb7d5U),
                                        .accent = ui::rgb(0xca9ee6U),
                                        .live = ui::rgb(0xa6d189U),
                                        .warning = ui::rgb(0xef9f76U)};
} // namespace tajs::editor
