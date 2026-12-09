#pragma once

#include <format>
#include <source_location>
#include <stdexcept>
#include <string_view>

namespace tajs::test {

// Throw to stop helpers at the failing invariant, including calls from workers
// that deliver their exceptions back to the test thread through a future.
inline void require(bool condition, std::string_view message, std::source_location location = std::source_location::current()) {
    if (!condition) {
        throw std::runtime_error(std::format("{} [{}:{}]", message, location.file_name(), location.line()));
    }
}

} // namespace tajs::test
