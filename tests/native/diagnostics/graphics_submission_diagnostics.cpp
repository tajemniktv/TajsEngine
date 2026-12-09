#include "tests/support/environment.h"
#include "engine/graphics/diagnostics/submission.h"

#include <stdexcept>

namespace {
void require(bool condition) {
    if (!condition)
        throw std::runtime_error("GPU submission lifecycle diagnostic contract failed.");
}
}

TEST(DiagnosticsSubmission, Contracts) {
    using namespace tajs::graphics;
    SubmissionLifecycle canceled(1, 1, 10);
    canceled.cancel(-1, 12);
    require(canceled.snapshot().phase == SubmissionPhase::Canceled && !canceled.snapshot().executed());
    require(canceled.snapshot().completed_ns == 12);

    SubmissionLifecycle completed(1, 2, 20);
    completed.fail(SubmissionError::None, -8);
    require(completed.snapshot().error == SubmissionError::None && completed.snapshot().error_code == 0);
    completed.executed(900, 21);
    require(completed.snapshot().executed() && completed.snapshot().fence_value == 0);
    completed.fenced(7);
    completed.fail(SubmissionError::Presentation, -9);
    completed.fail(SubmissionError::None, -10);
    completed.fail(SubmissionError::Validation, -11);
    require(!completed.complete(6, 25));
    require(completed.complete(7, 26));
    require(completed.snapshot().complete() && completed.snapshot().submission_id == 900 &&
            completed.snapshot().error == SubmissionError::Presentation && completed.snapshot().error_code == -9);
    require(!completed.complete(100, 30));

    SubmissionLifecycle unfenced(3, 10, 40);
    unfenced.executed(901, 41);
    unfenced.fail(SubmissionError::FenceSignal, -10);
    bool invalid_cancel = false;
    try {
        unfenced.cancel();
    } catch (std::logic_error const&) {
        invalid_cancel = true;
    }
    require(invalid_cancel && unfenced.snapshot().phase == SubmissionPhase::Executed && !unfenced.complete(100, 42));
    // A recovery signal may still make an executed batch collectible.
    unfenced.fenced(9);
    require(unfenced.complete(9, 43));

    SubmissionLifecycle lost(2, 4, 50);
    lost.executed(902, 51);
    lost.lost(55);
    require(lost.snapshot().executed() && lost.snapshot().phase == SubmissionPhase::Lost && !lost.snapshot().complete());
}
