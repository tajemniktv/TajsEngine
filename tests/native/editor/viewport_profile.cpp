#include "tests/support/environment.h"
#include "editor/diagnostics/viewport_profile.h"
#include "engine/core/document_json.h"
#include <fstream>

TEST(EditorInputDesktop, ViewportProfileRequiresUniqueMatchingGpuInterval) {
    using namespace tajs;
    auto frame = std::make_shared<renderer::CompletedRenderFrame>();
    frame->context.view_id = 9;
    frame->status = frame->gpu.status = diagnostics::Status::Valid;
    frame->gpu.frequency = 100000000;
    frame->gpu.ticks.assign(renderer::stages.size() + 1, 1000);
    frame->gpu.ticks.back() = 2000;
    editor::ProfileResult result{};
    result.frequency = 100000000;
    result.intervals.push_back({.begin = 800, .end = 2100, .sample = {.frame = {}, .provider = "RGP", .metrics = {}, .samples = 48}});
    auto const sample = editor::match_profile(result, {frame}, 9);
    EXPECT_EQ(sample.frame, frame);
    EXPECT_EQ(sample.samples, 48U);
    EXPECT_FALSE(editor::match_profile(result, {frame}, 8).frame);
    EXPECT_FALSE(editor::match_profile(result, {frame}, 0).frame);
    EXPECT_THROW((void)editor::match_profile(result, {frame, frame}, 9), std::runtime_error);
    result.frequency++;
    EXPECT_FALSE(editor::match_profile(result, {frame}, 9).frame);
    result.frequency--;
    result.intervals.front().end = 1999;
    EXPECT_FALSE(editor::match_profile(result, {frame}, 9).frame);
    result.intervals.front().end = 2100;
    frame->gpu.ticks.clear();
    EXPECT_FALSE(editor::match_profile(result, {frame}, 9).frame);
}

TEST(EditorInputDesktop, ViewportProfileRejectsStaleAndUnreliableCacheSamples) {
    using namespace tajs;
    using document_json::Json;
    test::TestDirectory dir;
    Json                data = {{"id", 1}, {"view_id", 9}, {"frequency", 100000000}, {"status", "complete"}, {"message", "OK"}};
    Json                submission = {{"frame", 15}, {"start_tick", 900}, {"end_tick", 2100}, {"samples", 10}};
    for (auto const* name : {"Instruction", "Scalar", "L0", "L1", "L2"})
        submission["caches"][name] = {{"requests", 20}, {"hits", 17}, {"misses", 3}};
    auto save = [&] {
        data["submissions"] = Json::array({submission});
        std::ofstream(dir.path() / "result.json") << data.dump();
    };
    save();
    auto read = [&] { return editor::read_profile_result(dir.path(), 1, 9); };
    EXPECT_TRUE(editor::read_profile_result(dir.path(), 2, 9).intervals.empty());
    EXPECT_TRUE(editor::read_profile_result(dir.path(), 1, 8).intervals.empty());
    auto const result = read();
    ASSERT_EQ(result.intervals.size(), 1U);
    EXPECT_EQ(result.intervals.front().sample.metrics.at("L2 hit rate").value, 85.);
    submission["samples"] = 3;
    save();
    EXPECT_TRUE(read().intervals.empty());
    submission["samples"] = 10;
    submission["caches"]["L2"]["misses"] = 4;
    save();
    EXPECT_THROW((void)read(), std::runtime_error);
}
