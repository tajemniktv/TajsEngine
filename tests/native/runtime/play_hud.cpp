#include "application/play_hud.h"

#include "tests/support/environment.h"

#include <chrono>

namespace tajs::runtime {
namespace {
using enum core::InputType;
using namespace std::chrono_literals;

TEST(RuntimePlayHud, KeyboardFocusAndLiveLightIsolation) {
    scene::SceneDocument  draft;
    auto const            lamp = draft.insert({.name = "Lamp", .components = {.light = scene::LightComponent{}}});
    assets::AssetDatabase database;
    PlaySession           play(draft, database);
    PlayPreview           preview(play);
    PlayHud               hud(preview);
    auto                  key = [&](unsigned code) { return hud.input({.type = KeyDown, .key = code}); };
    EXPECT_FALSE(key('W'));
    play.input({.type = KeyDown, .key = 'W'});
    auto const camera_revision = play.camera_revision();
    ASSERT_TRUE(key(0x70));
    ASSERT_TRUE(hud.visible());
    ASSERT_NE(hud.tree().focused(), nullptr);
    EXPECT_EQ(hud.tree().focused()->id, "hud.toggle");
    EXPECT_TRUE(hud.input({.type = KeyDown, .key = 0x70, .repeat = true}));
    EXPECT_TRUE(key(13));
    play.advance(80ms);
    ASSERT_EQ(play.world().lights.size(), 1);
    EXPECT_FLOAT_EQ(play.world().lights.front().properties.intensity, 0.F);
    EXPECT_EQ(play.camera_revision(), camera_revision);
    EXPECT_FLOAT_EQ(draft.get<scene::LightComponent>(lamp).properties.intensity, 120.F);
    EXPECT_TRUE(key(13));
    EXPECT_FLOAT_EQ(play.level().get<scene::LightComponent>(lamp).properties.intensity, 120.F);
    EXPECT_TRUE(key(9));
    ASSERT_NE(hud.tree().focused(), nullptr);
    EXPECT_EQ(hud.tree().focused()->id, "hud.brighten");
    EXPECT_TRUE(key(32));
    EXPECT_FLOAT_EQ(play.level().get<scene::LightComponent>(lamp).properties.intensity, 240.F);
    EXPECT_TRUE(key(9));
    EXPECT_TRUE(key(13));
    EXPECT_EQ(hud.tree().find("hud.title")->label, L"Sterowanie");
    EXPECT_EQ(hud.tree().focused()->id, "hud.language");
    EXPECT_TRUE(key(0x1b));
    EXPECT_FALSE(hud.visible());
    EXPECT_FALSE(key(0x1b));
}

TEST(RuntimePlayHud, EditorCheckpointRestoresLiveValuesBetweenFrames) {
    auto        root = std::make_shared<scene::SceneDocument>();
    auto const  lamp = root->insert({.name = "Lamp", .components = {.light = scene::LightComponent{}}});
    auto const  database = std::make_shared<assets::AssetDatabase>();
    PlayPreview preview(assets::new_asset_id(), root, database);
    PlayHud     hud(preview);
    auto        key = [&](unsigned code) { return hud.input({.type = KeyDown, .key = code}); };
    using enum PlayHud::CheckpointAction;
    EXPECT_FALSE(key(0x74));
    EXPECT_TRUE(key(0x70));
    ASSERT_NE(hud.tree().find("hud.load"), nullptr);
    EXPECT_FALSE(hud.tree().find("hud.load")->enabled);
    EXPECT_TRUE(key(0x78));
    EXPECT_EQ(hud.apply_checkpoint(), None);
    EXPECT_TRUE(key(13));
    EXPECT_TRUE(key(0x74));
    EXPECT_EQ(hud.apply_checkpoint(), Save);
    EXPECT_TRUE(preview.saved());
    EXPECT_TRUE(key(13));
    EXPECT_TRUE(hud.tree().find("hud.load")->enabled);
    EXPECT_FLOAT_EQ(preview.session().level().get<scene::LightComponent>(lamp).properties.intensity, 120.F);
    auto const first = preview.session().level().handle(lamp);
    EXPECT_TRUE(key(0x78));
    EXPECT_EQ(preview.session().level().handle(lamp), first);
    EXPECT_EQ(hud.apply_checkpoint(), Restore);
    EXPECT_NE(preview.session().level().handle(lamp), first);
    ASSERT_EQ(preview.session().world().lights.size(), 1);
    EXPECT_FLOAT_EQ(preview.session().world().lights.front().properties.intensity, 0.F);
    EXPECT_TRUE(key(13));
    EXPECT_FLOAT_EQ(preview.session().level().get<scene::LightComponent>(lamp).properties.intensity, 120.F);
    EXPECT_TRUE(key(0x78));
    EXPECT_EQ(hud.apply_checkpoint(), Restore);
    EXPECT_FLOAT_EQ(preview.session().level().get<scene::LightComponent>(lamp).properties.intensity, 0.F);
    EXPECT_FLOAT_EQ(root->get<scene::LightComponent>(lamp).properties.intensity, 120.F);
}

TEST(RuntimePlayHud, PointerAtResizedViewportAndNoLights) {
    scene::SceneDocument  draft;
    assets::AssetDatabase database;
    PlaySession           play(draft, database);
    PlayPreview           preview(play);
    PlayHud               hud(preview);
    ui::DrawList          list;
    hud.draw(list, {640, 480});
    EXPECT_TRUE(list.commands().empty());
    EXPECT_TRUE(hud.input({.type = KeyDown, .key = 0x70}));
    hud.draw(list, {320, 220});
    EXPECT_FALSE(list.commands().empty());
    EXPECT_EQ(hud.tree().find("hud.toggle"), nullptr);
    auto click = [&](std::string_view id) {
        auto const* button = hud.tree().find(id);
        ASSERT_NE(button, nullptr);
        auto const        bounds = button->bounds;
        core::Point const point{bounds.x + bounds.width * .5F, bounds.y + bounds.height * .5F};
        EXPECT_TRUE(hud.input({.type = PointerDown, .position = point, .button = core::PointerButton::Left}));
        EXPECT_TRUE(hud.captured());
        EXPECT_TRUE(hud.input({.type = PointerUp, .position = point, .button = core::PointerButton::Left}));
        EXPECT_FALSE(hud.captured());
    };
    click("hud.language");
    EXPECT_EQ(hud.tree().find("hud.value")->label, L"Brak świateł do regulacji");
    click("hud.resume");
    EXPECT_FALSE(hud.visible());
}
} // namespace
} // namespace tajs::runtime
