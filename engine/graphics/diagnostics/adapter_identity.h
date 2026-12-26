#pragma once

#include <windows.h>
#include <map>
#include <string>

namespace tajs::graphics {
// Resolve the adapter that actually submitted the frame. Unavailable driver
// information stays explicit even when the adapter can only be named by LUID.
std::map<std::string, std::string, std::less<>> adapter_identity(LUID luid);
} // namespace tajs::graphics
