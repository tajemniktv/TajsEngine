#pragma once

#include "editor/editor_controls.h"
#include "editor/property_widgets.h"

#include <array>

namespace tajs::editor {

enum class DetailsSection { Transform, Dimensions, Material, Light, Count };

class DetailsSections {
public:
    static constexpr unsigned first_id = 685;
    static constexpr unsigned count = static_cast<unsigned>(DetailsSection::Count);

    void create(HWND parent, HFONT body) {
        constexpr std::array names{L"Transform", L"Dimensions", L"Material", L"Lighting"};
        for (unsigned index = 0; index < handles_.size(); ++index) {
            auto &handle = handles_[index];
            handle = controls::create(parent, body, L"BUTTON", names[index], first_id + index,
                                      BS_OWNERDRAW | WS_TABSTOP);
            SetWindowSubclass(handle, property_button_message, 1, 0);
        }
    }

    HWND handle(DetailsSection section) const { return handles_[static_cast<unsigned>(section)]; }
    bool open(DetailsSection section) const { return expanded_[static_cast<unsigned>(section)]; }

    bool toggle(unsigned id) {
        if (id < first_id || id >= first_id + handles_.size()) {
            return false;
        }
        const auto index = id - first_id;
        expanded_[index] = !expanded_[index];
        InvalidateRect(handles_[index], nullptr, FALSE);
        return true;
    }

    bool paint(const DRAWITEMSTRUCT &item, HFONT heading) const {
        if (item.CtlID < first_id || item.CtlID >= first_id + handles_.size()) {
            return false;
        }
        paint_disclosure(item, heading, controls::control_text(item.hwndItem), expanded_[item.CtlID - first_id]);
        return true;
    }

    struct Rows {
        int transform, dimensions, material, light;
    };

    Rows rows(int top, bool directional) const {
        const auto transform = top + (directional ? 77 : 111);
        const auto next = transform + (open(DetailsSection::Transform) ? 84 : 34);
        return {transform, next, next + (open(DetailsSection::Dimensions) ? 84 : 34), next};
    }

private:
    std::array<HWND, count> handles_{};
    std::array<bool, count> expanded_{true, true, true, true};
};

} // namespace tajs::editor
