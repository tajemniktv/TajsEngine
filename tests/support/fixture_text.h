#pragma once

#include "tests/support/assertions.h"

#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

namespace tajs::test {

inline std::string read_text_fixture(std::filesystem::path const& path) {
    // Text mode normalizes Git's LF and CRLF checkout variants.
    std::ifstream input(path);
    require(static_cast<bool>(input), "Could not read the text fixture: " + path.string());
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}

} // namespace tajs::test
