#include "engine/assets/image_based_environment.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <numbers>
#include <stdexcept>

namespace tajs::assets {
namespace {
using DirectX::XMFLOAT3;
constexpr float pi = std::numbers::pi_v<float>;

void validate_image(core::LinearImage const& image, unsigned width, unsigned height) {
    if (image.width != width || image.height != height || image.pixels.size() != std::size_t(width) * height * 4U ||
        !std::ranges::all_of(image.pixels, [](float value) { return std::isfinite(value) && value >= 0; })) {
        throw std::invalid_argument("Image-based radiance must have the expected dimensions and finite nonnegative float pixels.");
    }
}

struct CubePoint {
    unsigned face;
    float    u, v;
};

CubePoint cube_point(XMFLOAT3 d) {
    float const x = std::abs(d.x), y = std::abs(d.y), z = std::abs(d.z);
    unsigned    face;
    float       u, v;
    if (x >= y && x >= z) {
        face = d.x >= 0 ? 0U : 1U;
        u = (d.x >= 0 ? -d.z : d.z) / x;
        v = -d.y / x;
    } else if (y >= z) {
        face = d.y >= 0 ? 2U : 3U;
        u = d.x / y;
        v = (d.y >= 0 ? d.z : -d.z) / y;
    } else {
        face = d.z >= 0 ? 4U : 5U;
        u = (d.z >= 0 ? d.x : -d.x) / z;
        v = -d.y / z;
    }
    // Source PNGs are vertically flipped relative to cubemap texture storage,
    // matching EXT_lights_image_based and Babylon's invertY upload contract.
    return {face, .5F * (u + 1), .5F * (1 - v)};
}

XMFLOAT3 cube_direction(unsigned face, float u, float v) {
    float const x = 2 * u - 1, y = 1 - 2 * v;
    switch (face) {
        case 0:
            return {1, -y, -x};
        case 1:
            return {-1, -y, x};
        case 2:
            return {x, 1, y};
        case 3:
            return {x, -1, -y};
        case 4:
            return {x, -y, 1};
        default:
            return {-x, -y, -1};
    }
}

XMFLOAT3 cube_sample(std::array<core::LinearImage, 6> const& faces, XMFLOAT3 direction) {
    auto const  point = cube_point(direction);
    auto const  size = faces[0].width;
    float const x = point.u * float(size) - .5F, y = point.v * float(size) - .5F;
    int const   left = static_cast<int>(std::floor(x)), top = static_cast<int>(std::floor(y));
    float const fx = x - float(left), fy = y - float(top);
    XMFLOAT3    result{};
    for (int dy = 0; dy < 2; ++dy) {
        for (int dx = 0; dx < 2; ++dx) {
            int      px = left + dx, py = top + dy;
            unsigned face = point.face;
            if (px < 0 || py < 0 || px >= static_cast<int>(size) || py >= static_cast<int>(size)) {
                auto const adjacent = cube_point(cube_direction(face, (float(px) + .5F) / float(size), (float(py) + .5F) / float(size)));
                face = adjacent.face;
                px = std::clamp(static_cast<int>(adjacent.u * float(size)), 0, static_cast<int>(size) - 1);
                py = std::clamp(static_cast<int>(adjacent.v * float(size)), 0, static_cast<int>(size) - 1);
            }
            auto const offset = (std::size_t(py) * size + static_cast<unsigned>(px)) * 4U;
            auto const weight = (dx == 0 ? 1 - fx : fx) * (dy == 0 ? 1 - fy : fy);
            result.x += faces[face].pixels[offset] * weight;
            result.y += faces[face].pixels[offset + 1] * weight;
            result.z += faces[face].pixels[offset + 2] * weight;
        }
    }
    return result;
}
} // namespace

void validate_image_based_environment(ImageBasedEnvironment const& environment) {
    auto const size = environment.source_face_size;
    if (!std::has_single_bit(size) || size > 4096U || environment.radiance_mips.empty() ||
        environment.radiance_mips.size() > std::bit_width(size)) {
        throw std::invalid_argument("An image-based environment needs power-of-two cube faces and a nonempty valid mip chain.");
    }
    for (auto const coefficient : environment.irradiance) {
        if (!std::isfinite(coefficient.x) || !std::isfinite(coefficient.y) || !std::isfinite(coefficient.z)) {
            throw std::invalid_argument("Environment spherical-harmonic coefficients must be finite.");
        }
    }
    for (std::size_t mip = 0; mip < environment.radiance_mips.size(); ++mip) {
        unsigned const face = size >> mip;
        validate_image(environment.radiance_mips[mip], 4U * face, 2U * face);
    }
}

core::LinearImage decode_environment_pixels(core::RgbaImage const& image, bool rgbd) {
    core::LinearImage unorm{.width = image.width, .height = image.height, .pixels = std::vector<float>(image.pixels.size())};
    std::ranges::transform(image.pixels, unorm.pixels.begin(), [](std::uint8_t value) { return float(value) / 255.F; });
    return decode_environment_pixels(unorm, rgbd);
}

core::LinearImage decode_environment_pixels(core::LinearImage const& image, bool rgbd) {
    if (image.width == 0 || image.height == 0 || image.pixels.size() != std::size_t(image.width) * image.height * 4U) {
        throw std::invalid_argument("An environment face must contain complete RGBA pixels.");
    }
    core::LinearImage result{.width = image.width, .height = image.height, .pixels = std::vector<float>(image.pixels.size())};
    for (std::size_t pixel = 0; pixel < image.pixels.size(); pixel += 4U) {
        float const divisor = rgbd ? image.pixels[pixel + 3] : 1.F;
        if (!std::isfinite(divisor) || divisor <= 0 || divisor > 1) {
            throw std::invalid_argument("RGBD environment pixels must have a nonzero normalized divisor channel.");
        }
        for (unsigned channel = 0; channel < 3; ++channel) {
            float const value = image.pixels[pixel + channel];
            if (!std::isfinite(value) || value < 0 || value > 1) {
                throw std::invalid_argument("Environment source channels must be finite UNORM values.");
            }
            // The extension's reference RGBD encoder uses gamma 2.2 before
            // PNG quantization. Ordinary LDR images retain standard sRGB.
            float const linear = rgbd               ? std::pow(value, 2.2F)
                                 : value <= .04045F ? value / 12.92F
                                                    : std::pow((value + .055F) / 1.055F, 2.4F);
            result.pixels[pixel + channel] = linear / divisor;
        }
        result.pixels[pixel + 3] = 1;
    }
    return result;
}

core::LinearImage environment_cube_to_latlong(std::array<core::LinearImage, 6> const& faces) {
    auto const size = faces[0].width;
    if (!std::has_single_bit(size) || size > 4096U) {
        throw std::invalid_argument("An environment cube face must have a valid power-of-two size.");
    }
    for (auto const& face : faces) {
        validate_image(face, size, size);
    }
    core::LinearImage result{.width = size * 4U, .height = size * 2U, .pixels = std::vector<float>(std::size_t(size) * size * 32U)};
    for (unsigned y = 0; y < result.height; ++y) {
        float const latitude = (float(y) + .5F) * pi / float(result.height);
        for (unsigned x = 0; x < result.width; ++x) {
            float const longitude = ((float(x) + .5F) / float(result.width) - .5F) * (2 * pi);
            // Native UV is atan2(x,-z); the source glTF frame reflects z.
            XMFLOAT3 const direction{std::sin(latitude) * std::sin(longitude), std::cos(latitude),
                                     std::sin(latitude) * std::cos(longitude)};
            auto const     color = cube_sample(faces, direction);
            auto const     offset = (std::size_t(y) * result.width + x) * 4U;
            result.pixels[offset] = color.x;
            result.pixels[offset + 1] = color.y;
            result.pixels[offset + 2] = color.z;
            result.pixels[offset + 3] = 1;
        }
    }
    return result;
}

XMFLOAT3 image_based_diffuse(ImageBasedEnvironment const& environment, XMFLOAT3 direction) {
    float const length = std::sqrt(direction.x * direction.x + direction.y * direction.y + direction.z * direction.z);
    if (!std::isfinite(length) || length == 0) {
        throw std::invalid_argument("Environment irradiance needs a finite nonzero direction.");
    }
    float const      x = direction.x / length, y = direction.y / length, z = -direction.z / length;
    std::array const basis{.2820947918F,
                           -.4886025119F * y,
                           .4886025119F * z,
                           -.4886025119F * x,
                           1.0925484306F * x * y,
                           -1.0925484306F * y * z,
                           .3153915653F * (3 * z * z - 1),
                           -1.0925484306F * x * z,
                           .5462742153F * (x * x - y * y)};
    XMFLOAT3         result{};
    for (std::size_t index = 0; index < basis.size(); ++index) {
        auto const value = environment.irradiance[index];
        result.x += value.x * basis[index] / pi;
        result.y += value.y * basis[index] / pi;
        result.z += value.z * basis[index] / pi;
    }
    return {std::max(0.F, result.x), std::max(0.F, result.y), std::max(0.F, result.z)};
}
} // namespace tajs::assets
