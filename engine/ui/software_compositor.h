#pragma once

#include "engine/ui/tajs_ui.h"

#include <d2d1.h>
#include <wrl/client.h>

namespace tajs::ui {
// CPU-only composition for native windows that show text and shapes before
// graphics startup. This backend has no texture bindings.
class SoftwareCompositor {
public:
    SoftwareCompositor();
    // Returns false if the host needs to invalidate and repaint.
    bool paint(HDC dc, RECT client, float dpi_scale, DrawList const& list, Color background);

private:
    Microsoft::WRL::ComPtr<ID2D1Factory>         factory_;
    Microsoft::WRL::ComPtr<ID2D1DCRenderTarget>  target_;
    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> brush_;
};
} // namespace tajs::ui
