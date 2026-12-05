#pragma once

#include "engine/scene/document.h"

#include <deque>
#include <functional>
#include <memory>
#include <unordered_map>

namespace tajs::assets
    {
    class AssetDatabase;
    }

namespace tajs::scene
    {
    struct ProjectRenderSettings;

    // Optional host focus retained with a transaction. It has no effect on authored data.
    struct AuthoringSelection
        {
        EntityId id = 0;
        };

    struct AuthoringSnapshot
        {
        LevelDocument                                 document;
        AuthoringSelection                            selection{};
        std::uint64_t                                 revision = 0;
        std::shared_ptr <const assets::AssetDatabase> database{};
        std::shared_ptr <const ProjectRenderSettings> project_settings{};
        assets::AssetId                               level{};
        };

    struct LevelDraft
        {
        LevelDocument      document;
        AuthoringSelection selection;
        std::uint64_t      revision = 0;
        };

    enum class HistoryDirection { Undo, Redo };

    class AuthoringHistory
        {
        public:
            using Prepare = std::function <void(const AuthoringSnapshot &)>;

            void reset(AuthoringSnapshot & current, AuthoringSnapshot initial);
            void visit(AuthoringSnapshot & current, AuthoringSnapshot next, const Prepare & prepare = {});
            const LevelDraft * parked_level(assets::AssetId level) const;
            void commit(AuthoringSnapshot & current, AuthoringSnapshot next, bool level_changed, const Prepare & prepare = {});
            // A host may publish many transient previews during one gesture. Record only its starting state.
            void commit_preview(AuthoringSnapshot & current, AuthoringSnapshot before);
            bool restore(AuthoringSnapshot & current, HistoryDirection direction, const Prepare & prepare = {});
            bool can_undo() const { return !undo_ . empty(); }
            bool can_redo() const { return !redo_ . empty(); }

        private:
            struct Entry
                {
                AuthoringSnapshot  snapshot;
                AuthoringSelection return_selection;
                };

            std::uint64_t allocate_revision();
            void          finish_commit();

            std::deque <Entry>                                                    undo_, redo_;
            std::unordered_map <assets::AssetId, LevelDraft, assets::AssetIdHash> parked_;
            std::uint64_t                                                         next_revision_ = 1;
        };
    } // namespace tajs::scene
