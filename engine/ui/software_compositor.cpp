#include "engine/ui/software_compositor.h"

#include "engine/ui/text_layout.h"

#include <algorithm>
#include <format>
#include <stdexcept>

namespace tajs::ui {
namespace {
void check(HRESULT result, std::string_view operation) {
    if (FAILED(result)) {
        throw std::runtime_error(std::format("{} failed (HRESULT 0x{:08X}).", operation, static_cast<unsigned>(result)));
    }
}

D2D1_RECT_F rect(Rect bounds) { return D2D1::RectF(bounds.x, bounds.y, bounds.right(), bounds.bottom()); }
D2D1_COLOR_F color(Color value) { return {value.r, value.g, value.b, value.a}; }

void rectangle(ID2D1RenderTarget& target, ID2D1SolidColorBrush& brush, DrawCommand const& command) {
    auto const bounds = rect(command.bounds);
    auto const radius = std::min({command.radius, command.bounds.width * .5F, command.bounds.height * .5F});
    brush.SetColor(color(command.color));
    target.FillRoundedRectangle(D2D1::RoundedRect(bounds, radius, radius), &brush);
    if (command.stroke.a > 0.F && command.bounds.width > 1.F && command.bounds.height > 1.F) {
        auto const inner = D2D1::RectF(bounds.left + .5F, bounds.top + .5F, bounds.right - .5F, bounds.bottom - .5F);
        auto const inner_radius = std::max(0.F, radius - .5F);
        brush.SetColor(color(command.stroke));
        target.DrawRoundedRectangle(D2D1::RoundedRect(inner, inner_radius, inner_radius), &brush);
    }
}
} // namespace

SoftwareCompositor::SoftwareCompositor() {
    check(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, factory_.GetAddressOf()), "Initialize software UI composition");
}

bool SoftwareCompositor::paint(HDC dc, RECT client, float dpi_scale, DrawList const& list, Color background) {
    if (!target_) {
        auto const properties = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_SOFTWARE,
                                                             D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE));
        check(factory_->CreateDCRenderTarget(&properties, target_.GetAddressOf()), "Create the software UI target");
        check(target_->CreateSolidColorBrush(D2D1::ColorF(0), brush_.GetAddressOf()), "Create the software UI brush");
    }
    check(target_->BindDC(dc, &client), "Bind the software UI target");
    target_->SetDpi(96.F * dpi_scale, 96.F * dpi_scale);
    target_->BeginDraw();
    target_->Clear(color(background));
    try {
        for (auto const& command : list.commands()) {
            if (command.type == DrawType::Image) {
                throw std::invalid_argument("Software UI composition does not support image bindings.");
            }
            auto const& bounds = command.bounds;
            auto const layout = command.type == DrawType::Text ? text_layout(command.text, {bounds.width, bounds.height}, command.font_size,
                                                                             command.semibold, command.font, command.text_overflow)
                                                               : nullptr;
            target_->PushAxisAlignedClip(rect(command.clip), D2D1_ANTIALIAS_MODE_ALIASED);
            if (layout) {
                brush_->SetColor(color(command.color));
                target_->DrawTextLayout(D2D1::Point2F(bounds.x, bounds.y), layout.Get(), brush_.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
            } else {
                rectangle(*target_.Get(), *brush_.Get(), command);
            }
            target_->PopAxisAlignedClip();
        }
    } catch (...) {
        static_cast<void>(target_->EndDraw());
        throw;
    }
    auto const result = target_->EndDraw();
    if (result == D2DERR_RECREATE_TARGET) {
        brush_.Reset();
        target_.Reset();
        return false;
    }
    check(result, "Paint the software UI");
    return true;
}
} // namespace tajs::ui
