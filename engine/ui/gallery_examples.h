#pragma once

#include "engine/ui/gallery.h"

namespace tajs::ui {
// Native window placement belongs to the host. A detached sample uses the same
// panel builder and data as the docked sample.
struct GalleryDockSample {
    unsigned activations = 0;
};

struct GalleryExampleHost {
    TextureId                                 image = 0;
    std::shared_ptr<GalleryDockSample>        panel;
    std::function<bool()>                     detached;
    std::function<void(std::optional<Point>)> detach;
    std::function<void(std::optional<Point>)> preview_detach;
};

inline constexpr std::string_view gallery_dock_target = "dock.redock_target";

void register_gallery_examples(Gallery& gallery, GalleryExampleHost host);
void register_detached_gallery_panel(Gallery& gallery, std::shared_ptr<GalleryDockSample> panel, std::function<void()> dock,
                                     std::function<bool(Point)> dock_target, std::function<void(std::optional<Point>)> preview);
} // namespace tajs::ui
