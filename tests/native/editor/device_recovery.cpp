#include "tests/support/editor_recovery.h"
#include "tests/support/environment.h"
#include "engine/graphics/d3d12/device.h"
#include "engine/graphics/diagnostics/device_removed.h"
#include "engine/project/project_authoring_session.h"
#include "engine/scene/authoring.h"
#include "editor/editor_project.h"
#include "engine/project/native_project.h"

namespace {
using namespace tajs;

enum class RecoveryCase { Resume, RecreationFailure, SaveConflict, RepeatedLoss };

void verify_recovery(RecoveryCase scenario) {
    bool const block_save = scenario == RecoveryCase::SaveConflict;
    bool const fail_recreation = scenario == RecoveryCase::RecreationFailure || block_save;
    bool const expect_save = scenario != RecoveryCase::Resume;
    if (test::execute_in_fresh_process())
        return;
    test::TestDirectory temp;
    auto const          path = temp.path() / "Recovery" / "Recovery.tproject";
    assets::AssetId     id;
    {
        scene::ProjectAuthoringSession original;
        id = original.add_scene({}, "Main", {}, {}, true);
        ASSERT_EQ(original.publish_new_project(path, "Recovery", id), id);
    }
    test::RecoveryProbe probe;
    unsigned            attempts = 0, prompts = 0, frames = 0;
    std::uint64_t       old_queue = 0, old_renderer = 0;
    auto                check_draft = [&](scene::ProjectAuthoringSession& session) {
        ASSERT_TRUE(session.find_scene(id));
        EXPECT_EQ(session.find_scene(id)->document->entities().size(), 1U);
        EXPECT_TRUE(session.dirty({scene::DocumentKind::Scene, id}));
        EXPECT_TRUE(session.settings_dirty());
        EXPECT_FALSE(session.startup_scene());
        // A recovery attempt must never silently commit a draft.
        editor::EditorProject disk;
        EXPECT_EQ(disk.open(path).level, id);
        EXPECT_TRUE(disk.session().find_scene(id)->document->entities().empty());
    };
    probe.presented = [&](scene::ProjectAuthoringSession& session, std::uint64_t queue, std::uint64_t renderer) {
        if (++frames == 1) {
            old_queue = queue;
            old_renderer = renderer;
            auto draft = *session.find_scene(id)->document;
            auto database = *session.database();
            scene::create_entity(draft, database, scene::EntityTemplate::Group, {});
            session.commit({.scene = id, .document = std::move(draft)});
            session.set_startup_scene({});
            return true;
        }
        EXPECT_NE(queue, old_queue);
        EXPECT_NE(renderer, old_renderer);
        check_draft(session);
        if (scenario == RecoveryCase::RepeatedLoss && frames == 2) {
            probe.inject = [](graphics::Device& device) {
                graphics::inject_device_loss_for_test(device.native(), graphics::DeviceLossPoint::BeforeExecute);
            };
            return true;
        }
        session.restore(scene::HistoryDirection::Undo);
        EXPECT_EQ(session.startup_scene(), id);
        session.restore(scene::HistoryDirection::Undo);
        EXPECT_FALSE(session.dirty());
        session.restore(scene::HistoryDirection::Redo);
        EXPECT_EQ(session.find_scene(id)->document->entities().size(), 1U);
        return false;
    };
    probe.inject = [fail_recreation](graphics::Device& device) {
        graphics::inject_device_loss_for_test(device.native(), fail_recreation ? graphics::DeviceLossPoint::BeforeExecute
                                                                               : graphics::DeviceLossPoint::AfterExecute);
    };
    probe.before_recreate = [&] {
        ++attempts;
        if (fail_recreation)
            throw std::runtime_error("replacement unavailable");
    };
    probe.prompt = [&](scene::ProjectAuthoringSession& session, std::wstring_view message) {
        EXPECT_TRUE(expect_save);
        if (++prompts == 1) {
            EXPECT_TRUE(message.contains(fail_recreation ? L"replacement unavailable" : L"also stopped working"));
        } else {
            if (!block_save || prompts > 2)
                throw std::runtime_error("Unexpected recovery retry");
            EXPECT_TRUE(message.contains(L"Save or restart failed"));
            EXPECT_TRUE(message.contains(L"project document changed"));
            scene::NativeProject other(path);
            EXPECT_FALSE(other.descriptor().startup_scene);
            other.set_startup_scene(id);
        }
        check_draft(session);
        if (block_save && prompts == 1) {
            // A concurrent project writer invalidates the descriptor baseline.
            scene::NativeProject(path).set_startup_scene({});
        }
    };
    test::run_recovery_editor(test::shader_assets(), path, probe);
    EXPECT_EQ(attempts, 1U);
    EXPECT_EQ(frames, fail_recreation ? 1U : 2U);
    EXPECT_EQ(prompts, block_save ? 2U : expect_save ? 1U : 0U);
    EXPECT_EQ(probe.saved, expect_save);
    editor::EditorProject reopened;
    auto const            opened = reopened.open(path);
    if (expect_save) {
        EXPECT_FALSE(opened.level);
        reopened.load_scene(id);
    } else {
        EXPECT_EQ(opened.level, id);
    }
    ASSERT_TRUE(reopened.session().find_scene(id));
    EXPECT_EQ(reopened.session().find_scene(id)->document->entities().size(), expect_save ? 1U : 0U);
}

TEST(EditorRecoveryDesktop, RecreatesGraphicsWithUnsavedSceneAndHistory) { verify_recovery(RecoveryCase::Resume); }
TEST(EditorRecoveryDesktop, SavesDraftWithoutGraphicsAfterFailedRecreation) { verify_recovery(RecoveryCase::RecreationFailure); }
TEST(EditorRecoveryDesktop, FailedSavePreservesDraftForRetry) { verify_recovery(RecoveryCase::SaveConflict); }
TEST(EditorRecoveryDesktop, RepeatedLossStopsRecreationAndOffersSave) { verify_recovery(RecoveryCase::RepeatedLoss); }
} // namespace
