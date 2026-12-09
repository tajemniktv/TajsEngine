#pragma once

namespace tajs::platform::diagnostics {
// Call before the first diagnostics timestamp. QPC remains the Windows baseline.
bool install_native_clock() noexcept;
}
