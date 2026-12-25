#pragma once

#include "engine/core/image_pixels.h"
#include "engine/ui/controls/containers.h"
#include "engine/ui/controls/collection.h"
#include "engine/ui/controls/controls.h"
#include "engine/ui/controls/inspection.h"

#include <unordered_map>

namespace tajs::ui {
using ReviewImage = std::shared_ptr<core::RgbaImage const>;

Widget& image_comparison(Widget& parent, std::string id, Rect bounds, UiStyle const& style, ReviewImage before, ReviewImage after);

struct ReviewOption {
    std::string  value;
    std::wstring label, group_label{};
};

struct ReviewEntry {
    std::string                                      key, parent{};
    std::wstring                                     title, detail{}, identity{};
    bool                                             blocking = false, warning = false;
    std::vector<InspectionField>                     fields{};
    std::wstring                                     previous{}, local{}, incoming{};
    std::vector<ReviewOption>                        options{};
    std::string                                      selected{};
    std::shared_ptr<std::vector<ReviewOption> const> shared_options{};
    std::vector<std::string>                         dependencies{};
    ReviewImage                                      before_image{}, after_image{};
    std::wstring                                     technical_detail{};
    // Entries in a group can apply common inline options together.
    std::wstring group{};
};

// Entries have unique stable keys. A parent references another entry, independent
// of input order. The browser and controls must outlive the retained widgets.
class ReviewBrowser {
public:
    using Refresh = std::function<void(std::string focus)>;
    using ChooseBatch = std::function<void(std::vector<std::string>, std::string)>;
    using Choose = std::function<void(std::string key, std::string value)>;
    void reset(std::vector<ReviewEntry> entries, std::string_view focus = {});
    void resolve(std::string const& key, std::string const& value);
    void build(Widget& parent, std::string id, Rect bounds, Controls& controls, Refresh refresh, Choose choose, ChooseBatch batch = {});
    [[nodiscard]] std::string selected_key() const;

private:
    struct Node {
        std::vector<std::size_t> children{};
        std::size_t              depth = 0;
        bool                     collapsed = false;
    };
    void filter();
    void select(std::size_t index);
    void follow(std::size_t index);
    void details(Widget& parent, std::string const& id, Rect bounds, Controls& controls, Refresh refresh, Choose choose, ChooseBatch batch);
    void toggle(std::size_t pos);
    std::vector<std::size_t>                     checked_;
    ReviewEntry                                  common_;
    std::vector<ReviewEntry>                     entries_;
    std::vector<Node>                            nodes_;
    std::unordered_map<std::string, std::size_t> index_;
    std::vector<std::size_t>                     roots_, visible_;
    std::size_t                                  selected_ = 0;
    bool                                         show_detail_ = false;
    bool                                         problems_only_ = false, reveal_ = true;
    std::wstring                                 query_;
    std::wstring                                 target_query_;
    std::vector<std::size_t>                     matches_;
    CollectionView                               model_;
    std::string                                  model_id_;
    ResizeGesture                                resize_;
    float                                        fraction_ = .41F, top_ = 0.F, detail_top_ = 0.F;
};
} // namespace tajs::ui
