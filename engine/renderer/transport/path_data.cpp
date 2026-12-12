#include "engine/renderer/transport/path_data.h"

#include "engine/assets/density_grid.h"
#include "engine/assets/absorption_spectrum.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <stdexcept>
#include <unordered_map>

namespace tajs::renderer {
namespace {
// SM 6 structured buffer indices, in 16-byte words. Check before allocating.
void check_capacity(std::size_t words) {
    if (words > (1U << 26U)) {
        throw std::length_error("Combined volume and emitter tables exceed 1 GiB.");
    }
}
} // namespace

std::vector<PathWord> build_path_data(std::span<scene::EvaluatedStaticMeshSection const> sections, std::span<MeshLight const> lights) {
    using namespace DirectX;
    bool const fields = std::ranges::any_of(sections, [](auto const& section) {
        return section.material.medium_inside_density || section.material.medium_outside_density ||
               section.material.medium_inside_spectrum || section.material.medium_outside_spectrum;
    });
    if (!fields && lights.empty()) {
        return {};
    }
    auto const header_size = fields ? 1 + sections.size() : 1U;
    check_capacity(header_size + 3 * lights.size());
    std::vector<PathWord>                                    data(header_size);
    std::unordered_map<assets::DensityGrid const*, unsigned> grids;
    auto const                                               append = [&](assets::DensityField const& field, XMFLOAT4X4 const& placement) {
        assets::validate_density_field(field);
        auto const& grid = *field.grid;
        auto const [entry, fresh] = grids.try_emplace(&grid, static_cast<unsigned>(data.size()));
        if (fresh) {
            auto const& samples = grid.density();
            check_capacity(data.size() + (samples.size() + 3U) / 4U);
            data.resize(data.size() + (samples.size() + 3U) / 4U);
            for (std::size_t i = 0; i < samples.size(); ++i) {
                data[entry->second + i / 4U][i % 4U] = std::bit_cast<unsigned>(samples[i]);
            }
        }
        auto const frame = XMMatrixInverse(nullptr, XMLoadFloat4x4(&placement)) * XMLoadFloat4x4(&field.local_to_unit);
        if (XMMatrixIsNaN(frame) || XMMatrixIsInfinite(frame)) {
            throw std::invalid_argument("A density volume needs an invertible world transform.");
        }
        XMFLOAT4X4 rows;
        XMStoreFloat4x4(&rows, XMMatrixTranspose(frame));
        auto const  offset = static_cast<unsigned>(data.size());
        auto const& extent = grid.dimensions();
        check_capacity(data.size() + 4U);
        data.push_back({extent[0], extent[1], extent[2], entry->second});
        for (unsigned i = 0; i < 3; ++i) {
            data.push_back(std::bit_cast<PathWord>(rows.m[i]));
        }
        return offset;
    };
    std::unordered_map<assets::AbsorptionSpectrum const*, unsigned> spectra;
    auto const append_spectrum = [&](assets::AbsorptionSpectrum const& spectrum, XMFLOAT3 absorption, XMFLOAT3 scattering) {
        if (!spectrum.matches(absorption, scattering)) {
            return 0U;
        }
        auto const [entry, fresh] = spectra.try_emplace(&spectrum, static_cast<unsigned>(data.size()));
        if (fresh) {
            auto const& samples = spectrum.coefficients();
            auto const& weights = assets::pbrt_spectrum::d65_transmission_weights();
            static_assert(assets::pbrt_spectrum::wavelength_count == 471U);
            check_capacity(data.size() + samples.size());
            for (std::size_t i = 0; i < samples.size(); ++i) {
                auto const& w = weights[i];
                data.push_back(std::bit_cast<PathWord>(std::array{w[0], w[1], w[2], samples[i]}));
            }
        }
        return entry->second;
    };
    if (fields) {
        for (std::size_t i = 0; i < sections.size(); ++i) {
            auto const& section = sections[i];
            auto const& material = section.material;
            if (material.medium_inside_density) {
                auto const offset = append(*material.medium_inside_density, section.transform);
                data[1 + i][0] = offset;
            }
            if (material.medium_outside_density) {
                auto const offset = append(*material.medium_outside_density, section.transform);
                data[1 + i][1] = offset;
            }
            if (material.medium_inside_spectrum) {
                auto const offset =
                    append_spectrum(*material.medium_inside_spectrum, material.medium_inside_absorption, material.medium_inside_scattering);
                data[1 + i][2] = offset;
            }
            if (material.medium_outside_spectrum) {
                auto const offset = append_spectrum(*material.medium_outside_spectrum, material.medium_outside_absorption,
                                                    material.medium_outside_scattering);
                data[1 + i][3] = offset;
            }
        }
    }
    data[0][0] = static_cast<unsigned>(data.size());
    check_capacity(data.size() + 3 * lights.size());
    data.reserve(data.size() + 3 * lights.size());
    for (auto const& light : lights) {
        auto const words = std::bit_cast<std::array<PathWord, 3>>(light);
        data.insert(data.end(), words.begin(), words.end());
    }
    return data;
}
} // namespace tajs::renderer
