#pragma once

#include "engine/renderer/frame/viewport_overlay.h"
#include "engine/renderer/visibility/frustum_culling.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <vector>

namespace tajs::editor {
struct CullingOverlay {
    std::vector<renderer::OverlayTriangle> triangles;
    std::size_t                            shown = 0;
    std::size_t                            total = 0;
    [[nodiscard]] bool truncated() const { return shown < total; }
};

// Reflow the candidate stream to fit a small viewport. These cells do not
// represent screen space. Each overlay triangle issues a separate draw,
// so cap the visible prefix and merge adjacent cells with the same state.
inline CullingOverlay culling_overlay(renderer::CullingGrid const& grid, unsigned width, unsigned height) {
    CullingOverlay panel;
    auto const&    bytes = grid.rgba;
    panel.total = bytes.size() / 4;
    if (bytes.size() % 4 || panel.total != std::uint64_t{grid.width} * grid.height)
        throw std::invalid_argument("Invalid camera culling grid dimensions.");
    while (panel.total && !bytes[panel.total * 4 - 1])
        --panel.total;
    if (!panel.total || width < 48 || height < 48)
        return panel;

    unsigned const columns = static_cast<unsigned>(std::min<std::size_t>({panel.total, 32U, width / 12}));
    unsigned const max_rows = std::min(16U, height / 12);
    panel.shown = std::min<std::size_t>(panel.total, columns * max_rows);
    unsigned const rows = static_cast<unsigned>((panel.shown + columns - 1) / columns);
    unsigned const cell = std::min({10U, (width - 24U) / columns, (height - 24U) / rows});
    auto const     rect = [&](unsigned x, unsigned y, unsigned w, unsigned h, std::uint32_t color) {
        float const             left = 2.F * float(x) / float(width) - 1.F;
        float const             right = 2.F * float(x + w) / float(width) - 1.F;
        float const             top = 1.F - 2.F * float(y) / float(height);
        float const             bottom = 1.F - 2.F * float(y + h) / float(height);
        DirectX::XMFLOAT2 const a{left, top}, b{right, top}, c{left, bottom}, d{right, bottom};
        panel.triangles.push_back({{a, b, c}, color});
        panel.triangles.push_back({{c, b, d}, color});
    };
    auto const rgba = [&](std::size_t i) {
        auto const* p = bytes.data() + i * 4;
        return std::uint32_t{p[0]} | (std::uint32_t{p[1]} << 8) | (std::uint32_t{p[2]} << 16) | (std::uint32_t{p[3]} << 24);
    };
    rect(6, 6, columns * cell + 8, rows * cell + 8, 0xff121212U);
    for (unsigned y = 0; y < rows; ++y) {
        unsigned const first = y * columns;
        unsigned const end = std::min(first + columns, static_cast<unsigned>(panel.shown));
        for (unsigned i = first; i < end;) {
            auto const color = rgba(i);
            unsigned   next = i + 1;
            while (next < end && rgba(next) == color)
                ++next;
            rect(10 + (i - first) * cell, 10 + y * cell, (next - i) * cell, cell - 1, color);
            i = next;
        }
    }
    if (panel.truncated())
        rect(10, 11 + rows * cell, columns * cell, 2, 0xff4545ffU);
    return panel;
}
} // namespace tajs::editor
