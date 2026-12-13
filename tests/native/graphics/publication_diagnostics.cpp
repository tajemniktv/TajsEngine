#include "engine/core/diagnostics/publication.h"
#include "engine/graphics/diagnostics/device_removed.h"

#include <gtest/gtest.h>
#include <dxgi.h>

#include <chrono>
#include <future>
#include <iostream>

namespace {
using namespace tajs::diagnostics;

TEST(GraphicsPublicationDiagnostics, DelayedReplacementPreservesPublishedSource) {
    Recorder           recorder;
    PublicationTracker preview(47, recorder);
    preview.queue(1);
    preview.finish(1, true);
    auto const initial = preview.active();
    ASSERT_TRUE(initial.request_id);
    std::promise<Id> delayed;
    auto             result = delayed.get_future();
    preview.queue(2);
    preview.queue(3);
    delayed.set_value(2);
    preview.finish(result.get(), true);
    EXPECT_EQ(preview.active(), initial);
    ASSERT_TRUE(preview.current(3));
    auto const before = recorder.publication_failure();
    ASSERT_EQ(before.count, 1U);
    EXPECT_EQ(before.pending[0].key.source_revision, 3U);
    preview.finish(3, true);
    auto const current = preview.active();
    EXPECT_EQ(current, before.pending[0].key);
    EXPECT_EQ(current.world_id, initial.world_id);
    EXPECT_EQ(current.view_id, 47U);
    EXPECT_NE(current.request_id, initial.request_id);
    auto const events = recorder.snapshot().events;
    ASSERT_EQ(events.size(), 6U);
    EXPECT_EQ(events[2].publication, PublicationStage::Queued);
    EXPECT_EQ(events[3].publication, PublicationStage::Replaced);
    EXPECT_EQ(events[2].related_id, events[3].related_id);
    EXPECT_EQ(events[3].payload[2], 2U);
    EXPECT_EQ(events[5].related_id, current.request_id);
    EXPECT_EQ(events[5].publication, PublicationStage::Accepted);
    preview.queue(4);
    preview.finish(4, false);
    EXPECT_EQ(preview.active(), current);
    auto const after = recorder.publication_failure();
    EXPECT_EQ(after.count, 0U);
    EXPECT_EQ(after.last_failed.key.source_revision, 4U);
}

TEST(GraphicsPublicationDiagnostics, FailureSurvivesHistoryWrapAndAbandonment) {
    Recorder           recorder(Settings{.event_capacity = 16, .frame_capacity = 16});
    PublicationTracker preview(82, recorder);
    preview.queue(7);
    preview.finish(7, true);
    auto const key = preview.active();
    record_publication(key, PublicationStage::Recorded, recorder, 31, 401, 12, 14);
    record_publication(key, PublicationStage::Retired, recorder, 31, 401, 12, 14, Status::Valid, Status::Valid);
    record_publication(key, PublicationStage::Recorded, recorder, 32, 402, 14, 16);
    preview.queue(8);
    preview.abandon();
    for (unsigned i = 0; i < 32; ++i) {
        recorder.publish(make_event(EventKind::Presentation, Category::Present, "UI redraw"));
    }
    auto const record = recorder.publication_failure();
    EXPECT_GT(recorder.statistics().events_overwritten, 0U);
    ASSERT_EQ(record.count, 1U);
    EXPECT_EQ(record.last_completed.frame_id, 31U);
    EXPECT_EQ(record.pending[0].frame_id, 32U);
    EXPECT_EQ(record.pending[0].key, key);
    EXPECT_EQ(record.pending[0].gpu_status, Status::NotRecorded);
    tajs::graphics::DeviceRemovedError const failure(DXGI_ERROR_DEVICE_REMOVED, "Injected failure", record.report());
    std::string_view const                   message = failure.what();
    EXPECT_TRUE(message.contains("Last completed world="));
    EXPECT_TRUE(message.contains("view=82 revision=7"));
    EXPECT_TRUE(message.contains("samples=[14,16) gpu=not_recorded"));
    record_publication(key, PublicationStage::Retired, recorder, 32, 402, 14, 16, Status::Error, Status::Error);
    auto const failed = recorder.publication_failure();
    EXPECT_EQ(failed.count, 0U);
    EXPECT_EQ(failed.last_completed.frame_id, 31U);
    EXPECT_EQ(failed.last_failed.frame_id, 32U);
    recorder.clear();
    EXPECT_EQ(recorder.publication_failure().last_completed.frame_id, 0U);
}

TEST(GraphicsPublicationDiagnostics, ProducerCostAndBoundedRetention) {
    constexpr unsigned iterations = 1024;
    for (bool enabled : {false, true}) {
        Recorder             recorder(Settings{.enabled = enabled, .event_capacity = 16, .frame_capacity = 16});
        PublicationKey const key{6, 8, 2, 1};
        auto const           start = std::chrono::steady_clock::now();
        for (unsigned i = 1; i <= iterations; ++i) {
            record_publication(key, PublicationStage::Recorded, recorder, i, 80, 2, 4);
            record_publication(key, PublicationStage::Retired, recorder, i, 80, 2, 4);
        }
        auto const elapsed = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - start);
        auto const record = recorder.publication_failure();
        ASSERT_EQ(record.count, 0U);
        EXPECT_EQ(record.last_completed.frame_id, enabled ? iterations : 0U);
        EXPECT_EQ(record.staging_drops, 0U);
        EXPECT_EQ(recorder.statistics().events_published, enabled ? iterations * 2U : 0U);
        std::cout << "publication enabled=" << enabled << " producer_ns_per_pair=" << elapsed.count() / iterations
                  << " retained_bytes=" << sizeof(record) << " staging_drops=" << record.staging_drops
                  << " history_overwrites=" << recorder.statistics().events_overwritten << '\n';
        if (enabled) {
            for (std::size_t i = 0; i < Recorder::event_staging_capacity + 1; ++i) {
                record_publication(key, PublicationStage::Recorded, recorder, i + 1, 91);
            }
            auto const full = recorder.publication_failure();
            EXPECT_EQ(full.count, full.pending.size());
            EXPECT_EQ(full.staging_drops, 1U);
            EXPECT_EQ(full.evictions, Recorder::event_staging_capacity - full.pending.size());
            EXPECT_EQ(full.pending.back().frame_id, Recorder::event_staging_capacity);
        }
    }
}
} // namespace
