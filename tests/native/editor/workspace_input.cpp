#include "tests/support/environment.h"
#include "editor/document_views.h"
#include "editor/workspace.h"
#include "engine/platform/window.h"

#include <memory>
#include <vector>

TEST(EditorInputDesktop, SculptHoverReceivesModifierChangesWithoutPointerMotion) {
    using namespace tajs;

    platform::Window  window(nullptr);
    editor::Workspace workspace(window);
    auto              level = std::make_shared<editor::LevelDocumentViewState>();
    level->terrain_sculpt = true;
    level->terrain_sculpt_available = true;
    workspace.set_document_tabs(
        {
            {.view = 1,
             .document = {scene::DocumentKind::Level, assets::new_asset_id()},
             .title = L"Terrain",
             .dirty = false,
             .level_state = level},
        },
        1);
    workspace.resize(1280.F, 720.F);
    std::vector<ui::InputEvent> moves;
    workspace.set_terrain_input([&](ui::InputEvent const& event, ui::Rect) {
        if (event.type == ui::InputType::PointerMove) {
            moves.push_back(event);
        }
        return event.type == ui::InputType::PointerDown ? ui::InputReply::Capture : ui::InputReply::Handled;
    });
    auto const      viewport = workspace.viewport_rect();
    ui::Point const point{viewport.x + viewport.width * .5F, viewport.y + viewport.height * .5F};
    workspace.input({.type = ui::InputType::PointerMove, .position = point});
    workspace.input({.type = ui::InputType::KeyDown, .key = VK_CONTROL, .control = true});
    workspace.input({.type = ui::InputType::KeyUp, .key = VK_CONTROL, .repeat = true});
    ASSERT_EQ(moves.size(), 3U);
    EXPECT_TRUE(moves[1].control);
    EXPECT_FALSE(moves[2].control);
    EXPECT_EQ(moves[1].position, point);
    EXPECT_EQ(moves[2].position, point);

    workspace.input({.type = ui::InputType::PointerDown, .position = point, .button = ui::PointerButton::Left});
    ASSERT_TRUE(workspace.input_captured());
    workspace.input({.type = ui::InputType::KeyDown, .key = VK_SHIFT, .shift = true});
    EXPECT_EQ(moves.size(), 3U);
    workspace.cancel_input();
}
