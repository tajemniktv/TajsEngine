#pragma once

#include "engine/ui/typography.h"

#include <dwrite_3.h>
#include <wrl/client.h>

#include <memory>

namespace tajs::ui {
struct DWriteCatalogSnapshot {
    std::uint64_t                                  generation = 0;
    Microsoft::WRL::ComPtr<IDWriteFactory>         factory{};
    Microsoft::WRL::ComPtr<IDWriteFactory6>        factory6{};
    Microsoft::WRL::ComPtr<IDWriteFontCollection2> typographic{};
    Microsoft::WRL::ComPtr<IDWriteFontCollection>  legacy{};
    bool                                           has_fluent_icons = false;
    bool                                           has_mdl2_assets = false;
};

[[nodiscard]] IDWriteFactory& shared_dwrite_factory();
[[nodiscard]] IDWriteFactory6* shared_dwrite_factory6();
[[nodiscard]] std::shared_ptr<DWriteCatalogSnapshot const> current_dwrite_catalog();
[[nodiscard]] DWriteCatalogSnapshot const* style_dwrite_catalog(ResolvedTextStyle const& style) noexcept;
} // namespace tajs::ui
