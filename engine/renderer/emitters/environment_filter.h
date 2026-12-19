#pragma once

#include "engine/core/image_pixels.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <limits>
#include <numbers>
#include <stdexcept>
#include <utility>
#include <vector>

namespace tajs::renderer {
namespace environment_filter {
constexpr unsigned width = 256, height = 64, lobes = 9;
constexpr double   pi = std::numbers::pi;
using Row = std::array<std::complex<double>, width>;
using Spectrum = std::array<Row, 3>;

// All longitudes on a given parallel see circular shifts of the same
// kernel. Transform each RGB row once and sum over parallels in frequency
// space. The inverse below is unscaled since normalization uses the DC sum.
inline void transform(Row& row, bool inverse = false) {
    static const auto roots = [] {
        std::array<std::complex<double>, width / 2> result{};
        for (unsigned i = 0; i < width / 2; ++i)
            result[i] = std::polar(1., -2 * pi * i / width);
        return result;
    }();
    for (unsigned i = 1, j = 0; i < width; ++i) {
        unsigned bit = width / 2;
        for (; j & bit; bit /= 2)
            j ^= bit;
        j ^= bit;
        if (i < j)
            std::swap(row[i], row[j]);
    }
    for (unsigned half = 1; half < width; half *= 2) {
        for (unsigned j = 0; j < half; ++j) {
            auto root = roots[j * (width / 2 / half)];
            if (inverse)
                root = std::conj(root);
            for (unsigned i = j; i < width; i += 2 * half) {
                auto odd = root * row[i + half];
                row[i + half] = row[i] - odd;
                row[i] += odd;
            }
        }
    }
}

// Exact area overlap of piecewise-constant latlong pixels. Accumulate
// radiance times solid angle so an isolated hot source cannot be skipped.
inline auto project(core::LinearImage const& input) {
    std::vector<Spectrum> rows(height);
    double                dx = double(input.width) / width, dy = double(input.height) / height;
    for (unsigned y = 0; y < height; ++y) {
        double top = y * dy, bottom = (y + 1) * dy;
        for (unsigned sy = unsigned(top); sy < bottom; ++sy) {
            double strip =
                std::cos(pi * std::max(top, double(sy)) / input.height) - std::cos(pi * std::min(bottom, double(sy + 1)) / input.height);
            for (unsigned x = 0; x < width; ++x) {
                double left = x * dx, right = (x + 1) * dx;
                for (unsigned sx = unsigned(left); sx < right; ++sx) {
                    double overlap = std::min(right, double(sx + 1)) - std::max(left, double(sx));
                    double weight = strip * overlap / dx;
                    auto   index = 4 * (std::size_t(sy) * input.width + sx);
                    for (unsigned c = 0; c < 3; ++c)
                        rows[y][c][x] += weight * input.pixels[index + c];
                }
            }
        }
        for (auto& channel : rows[y])
            transform(channel);
    }
    return rows;
}

// The kernel is even in longitude and symmetric in its two polar angles.
// Cache the real half-spectrum for each unordered pair of rows.
using Kernel = std::array<double, width / 2 + 1>;
inline unsigned pair_index(unsigned a, unsigned b) {
    // Reflect both parallels across the equator. The canonical triangle
    // contains height - 2*lo entries in each row.
    auto [lo, hi] = std::minmax({a, b});
    if (lo + hi >= height) {
        lo = height - 1 - std::max(a, b);
        hi = height - 1 - std::min(a, b);
    }
    return lo * (height - lo) + hi;
}

inline auto make_kernels() {
    std::vector<std::array<Kernel, lobes>> kernels(height / 2 * (height / 2 + 1));
    std::array<double, width / 2 + 1>      cosines{};
    for (unsigned i = 0; i <= width / 2; ++i)
        cosines[i] = std::cos(2 * pi * i / width);
    for (unsigned y = 0; y < height; ++y) {
        double theta = (y + .5) * pi / height;
        for (unsigned z = 0; z <= y && z + y < height; ++z) {
            double other = (z + .5) * pi / height;
            double along = std::cos(theta) * std::cos(other);
            double around = std::sin(theta) * std::sin(other);
            for (unsigned l = 0; l < lobes; ++l) {
                double r = double(l + 1) / (lobes - 1);
                double a2 = r * r * r * r;
                Row    row{};
                for (unsigned i = 0; i <= width / 2; ++i) {
                    double mu = std::clamp(along + around * cosines[i], 0., 1.);
                    double weight = mu;
                    if (l < lobes - 1) {
                        // At normal view H.N²=(1+L.N)/2. The projected
                        // GGX lobe is D(H)*G1(L)/4. Constants cancel.
                        double d = 1 + (a2 - 1) * (1 + mu) * .5;
                        weight = mu / ((mu + std::sqrt(a2 + (1 - a2) * mu * mu)) * d * d);
                    }
                    row[i] = weight;
                    if (i)
                        row[width - i] = weight;
                }
                transform(row);
                auto& kernel = kernels[pair_index(y, z)][l];
                for (unsigned i = 0; i <= width / 2; ++i)
                    kernel[i] = row[i].real();
            }
        }
    }
    return kernels;
}
} // namespace environment_filter

inline core::LinearImage filter_environment(core::LinearImage const& input) {
    using namespace environment_filter;
    if (!input.width || !input.height || std::size_t(input.width) * input.height > std::numeric_limits<std::size_t>::max() / 4 ||
        input.pixels.size() != std::size_t(input.width) * input.height * 4)
        throw std::invalid_argument("Environment filtering requires complete RGBA pixels.");
    auto              rows = project(input);
    static const auto kernels = make_kernels();
    core::LinearImage result{.width = width, .height = height * lobes, .pixels = std::vector<float>(width * height * lobes * 4, 1.F)};
    for (unsigned y = 0; y < height; ++y) {
        std::array<Spectrum, lobes> sums{};
        std::array<double, lobes>   masses{};
        for (unsigned z = 0; z < height; ++z) {
            double      strip = std::cos(pi * z / height) - std::cos(pi * (z + 1) / height);
            auto const& pair = kernels[pair_index(y, z)];
            for (unsigned l = 0; l < lobes; ++l) {
                masses[l] += strip * pair[l][0];
                for (unsigned c = 0; c < 3; ++c) {
                    for (unsigned i = 0; i <= width / 2; ++i)
                        sums[l][c][i] += rows[z][c][i] * pair[l][i];
                }
            }
        }
        for (unsigned l = 0; l < lobes; ++l) {
            for (unsigned c = 0; c < 3; ++c) {
                auto& row = sums[l][c];
                for (unsigned i = 1; i < width / 2; ++i)
                    row[width - i] = std::conj(row[i]);
                transform(row, true);
                for (unsigned x = 0; x < width; ++x) {
                    double radiance = row[x].real() / (width * masses[l]);
                    if (!std::isfinite(radiance))
                        throw std::invalid_argument("Environment radiance must be finite.");
                    result.pixels[4 * ((l * height + y) * width + x) + c] =
                        float(std::clamp(radiance, 0., double(std::numeric_limits<float>::max())));
                }
            }
        }
    }
    return result;
}

// Keep a bounded set of high-contrast texels at source resolution. Selection
// uses incident flux, so a polar texel competes with its actual solid angle.
// Overflow stays in the ordinary convolution. The input is scratch storage
// after the renderer has staged the original image for transport misses.
inline core::LinearImage filter_environment(core::LinearImage& input, unsigned& count) {
    using namespace environment_filter;
    count = 0;
    if (input.width < width || input.height < 2 * height || input.pixels.size() != std::size_t(input.width) * input.height * 4)
        return filter_environment(std::as_const(input));
    auto solid_angle = [&](unsigned y) {
        return 2 * pi / input.width * (std::cos(pi * y / input.height) - std::cos(pi * (y + 1) / input.height));
    };
    auto   maximum = [&](std::size_t i) { return std::max({0.F, input.pixels[i], input.pixels[i + 1], input.pixels[i + 2]}); };
    double total = 0;
    float  highest = 0;
    for (unsigned y = 0; y < input.height; ++y) {
        double sum = 0;
        for (unsigned x = 0; x < input.width; ++x) {
            float value = maximum(4 * (std::size_t(y) * input.width + x));
            highest = std::max(highest, value);
            sum += value;
        }
        total += sum * solid_angle(y);
    }
    // Limit extra shading work to highlights above four stops over the mean.
    double threshold = 16 * total / (4 * pi);
    if (highest <= threshold)
        return filter_environment(std::as_const(input));
    struct Peak {
        unsigned x, y;
        double   flux;
    };
    constexpr unsigned capacity = 16;
    static_assert(capacity * 2 <= width);
    std::array<Peak, capacity> selected{};
    auto                       weaker = [](Peak a, Peak b) { return a.flux > b.flux; };
    for (unsigned y = 0; y < input.height; ++y) {
        double area = solid_angle(y);
        for (unsigned x = 0; x < input.width; ++x) {
            double excess = maximum(4 * (std::size_t(y) * input.width + x)) - threshold;
            if (excess <= 0)
                continue;
            Peak p{x, y, excess * area};
            if (count == capacity) {
                if (p.flux <= selected.front().flux)
                    continue;
                std::pop_heap(selected.begin(), selected.end(), weaker);
                --count;
            }
            selected[count++] = p;
            std::push_heap(selected.begin(), selected.begin() + count, weaker);
        }
    }
    std::array<float, 4 * width> metadata{};
    for (unsigned j = 0; j < count; ++j) {
        auto const [x, y, flux] = selected[j];
        auto   i = 4 * (std::size_t(y) * input.width + x);
        double phi = 2 * pi * ((x + .5) / input.width - .5);
        double theta = pi * (y + .5) / input.height;
        auto*  row = metadata.data() + 8 * j;
        row[0] = float(std::sin(theta) * std::sin(phi));
        row[1] = float(std::cos(theta));
        row[2] = float(-std::sin(theta) * std::cos(phi));
        // Shared exponent keeps weak and very bright flux representable in FP16.
        int exponent = 0;
        std::frexp(flux, &exponent);
        row[7] = float(exponent);
        double fraction = threshold / maximum(i);
        for (unsigned c = 0; c < 3; ++c) {
            float& original = input.pixels[i + c];
            float  remainder = float(original * fraction);
            row[4 + c] = float(std::ldexp((original - remainder) * solid_angle(y), -exponent));
            original = remainder;
        }
    }
    auto result = filter_environment(std::as_const(input));
    if (count) {
        // Cosine diffuse has no sharp peak. Restore the extracted flux in
        // its strip once at publication instead of per visible receiver.
        std::array<double, capacity> scale{};
        for (unsigned j = 0; j < count; ++j)
            scale[j] = std::exp2(double(metadata[8 * j + 7])) / pi;
        for (unsigned y = 0; y < height; ++y) {
            double theta = pi * (y + .5) / height;
            double sine = std::sin(theta), ny = std::cos(theta);
            for (unsigned x = 0; x < width; ++x) {
                double phi = 2 * pi * ((x + .5) / width - .5);
                double nx = sine * std::sin(phi), nz = -sine * std::cos(phi);
                auto   i = 4 * (((lobes - 1) * height + y) * width + x);
                for (unsigned j = 0; j < count; ++j) {
                    auto const* row = metadata.data() + 8 * j;
                    double      w = scale[j] * std::max(0., nx * row[0] + ny * row[1] + nz * row[2]);
                    for (unsigned c = 0; c < 3; ++c)
                        result.pixels[i + c] += float(w * row[4 + c]);
                }
            }
        }
        result.pixels.insert(result.pixels.end(), metadata.begin(), metadata.end());
        ++result.height;
    }
    return result;
}
} // namespace tajs::renderer
