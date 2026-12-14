#pragma once

#include "engine/core/diagnostics/diagnostics.h"
#include "engine/core/tasks.h"

namespace tajs::application {

// Keep the optional Tracy listener and workers scoped to the host modes that
// support live profiling. A native test or CPU utility can still record native
// diagnostics without creating the Tracy client.
class TracyRuntime {
public:
    TracyRuntime() {
#if defined(TAJS_TRACY_ENABLED)
        tracy::StartupProfiler();
#endif
    }

    ~TracyRuntime() {
#if defined(TAJS_TRACY_ENABLED)
        core::drain_tasks();
        tracy::ShutdownProfiler();
#endif
    }

    TracyRuntime(TracyRuntime const&) = delete;
    TracyRuntime& operator=(TracyRuntime const&) = delete;
};

} // namespace tajs::application
