#pragma once

#include "engine/core/image_pixels.h"
#include "engine/scene/render_world.h"

#include <array>

namespace tajs::renderer {
struct CausticSettings {
    unsigned      width = 512;
    unsigned      height = 288;
    unsigned      photons_per_axis = 256;
    unsigned      max_specular_events = 6;
    float         radius_m = .08F;
    std::uint32_t seed = 1;
};

struct CausticCapture {
    core::LinearImage     image;
    scene::EntityId       light = 0;
    unsigned              launched = 0;
    unsigned              deposited = 0;
    unsigned              truncated = 0;
    unsigned              unsupported_sections = 0;
    unsigned              unsupported_paths = 0;
    unsigned              specular_sections = 0;
    unsigned              receiver_sections = 0;
    std::array<double, 3> launched_flux{};
    std::array<double, 3> deposited_flux{};
};

// CPU diagnostic. Only the first active directional light, one or more
// smooth specular events and a camera-visible Lambertian receiver contribute.
// Unsupported materials terminate paths as opaque blockers.
CausticCapture capture_photon_caustics(scene::RenderWorldSnapshot const& world, CausticSettings const& settings = {});
} // namespace tajs::renderer
