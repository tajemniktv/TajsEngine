#pragma once

#include <algorithm>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace tajs::assets {
using ImportDecisions = std::map<std::string, std::string>;

struct ImportChoice {
    std::string value, label;
};

struct ImportReviewRow {
    std::string                                      key, title, detail;
    std::vector<ImportChoice>                        choices{};
    std::string                                      selected{};
    bool                                             blocking = false;
    bool                                             warning = false;
    std::string                                      parent{}, previous{}, local{}, incoming{};
    std::shared_ptr<std::vector<ImportChoice> const> targets{};
    std::vector<std::pair<std::string, std::string>> properties{};

    [[nodiscard]] bool allows(std::string const& value) const {
        return std::ranges::contains(choices, value, &ImportChoice::value) ||
               (targets && std::ranges::contains(*targets, value, &ImportChoice::value));
    }
};

struct ImportReview {
    std::string                  summary;
    std::vector<ImportReviewRow> rows;
    [[nodiscard]] bool blocked() const { return std::ranges::any_of(rows, &ImportReviewRow::blocking); }
};
} // namespace tajs::assets
