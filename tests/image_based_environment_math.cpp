#include "engine/assets/image_based_environment.h"

#include <algorithm>
#include <cmath>
#include <iostream>
#include <numbers>
#include <stdexcept>

namespace {
using namespace tajs;
using DirectX::XMFLOAT3;
void require(bool valid, char const* message) {
    if (!valid) {
        throw std::runtime_error(message);
    }
}
void near_value(float actual, float expected, float tolerance, char const* message) {
    require(std::abs(actual - expected) <= tolerance, message);
}
core::LinearImage constant(unsigned size, XMFLOAT3 color) {
    core::LinearImage image{.width = size, .height = size, .pixels = std::vector<float>(std::size_t(size) * size * 4U)};
    for (std::size_t i = 0; i < image.pixels.size(); i += 4U) {
        image.pixels[i] = color.x;
        image.pixels[i + 1] = color.y;
        image.pixels[i + 2] = color.z;
        image.pixels[i + 3] = 1;
    }
    return image;
}
} // namespace

int main() try {
    core::RgbaImage encoded{.width = 1, .height = 1, .pixels = {128, 64, 255, 64}};
    auto            linear = assets::decode_environment_pixels(encoded, true);
    near_value(linear.pixels[0], std::pow(128.F / 255, 2.2F) * 255 / 64, 1e-6F, "RGBD must linearize before division.");
    near_value(linear.pixels[2], 255.F / 64, 1e-6F, "RGBD must retain radiance above one.");
    encoded.pixels[3] = 0;
    bool rejected = false;
    try {
        static_cast<void>(assets::decode_environment_pixels(encoded, true));
    } catch (std::invalid_argument const&) {
        rejected = true;
    }
    require(rejected, "An invalid zero RGBD divisor must not become infinite or silently black.");
    core::LinearImage encoded16{.width = 1, .height = 1, .pixels = {1, 0, 0, 1.F / 65535}};
    near_value(assets::decode_environment_pixels(encoded16, true).pixels[0], 65535, .01F,
               "16-bit RGBD must preserve divisors below the 8-bit quantization step.");

    std::array<core::LinearImage, 6> faces{constant(16, {1, 0, 0}), constant(16, {2, 0, 0}), constant(16, {3, 0, 0}),
                                           constant(16, {4, 0, 0}), constant(16, {5, 0, 0}), constant(16, {6, 0, 0})};
    auto const                       panorama = assets::environment_cube_to_latlong(faces);
    auto                             sample = [&](unsigned x, unsigned y, unsigned channel = 0U) {
        return panorama.pixels[(std::size_t(y) * panorama.width + x) * 4 + channel];
    };
    near_value(sample(48, 16), 1, 1e-5F, "Positive native X must sample source +X.");
    near_value(sample(16, 16), 2, 1e-5F, "Negative native X must sample source -X.");
    near_value(sample(32, 0), 3, 1e-5F, "The panorama north pole must sample source +Y.");
    near_value(sample(32, 31), 4, 1e-5F, "The panorama south pole must sample source -Y.");
    near_value(sample(32, 16), 5, 1e-5F, "Native -Z must sample source +Z after the handedness reflection.");
    near_value(sample(0, 16), 6, 1e-5F, "Native +Z must sample source -Z across the panorama seam.");
    for (auto& face : faces) {
        face = constant(16, {7, 3, 2});
    }
    auto seamless = assets::environment_cube_to_latlong(faces);
    for (std::size_t i = 0; i < seamless.pixels.size(); i += 4) {
        near_value(seamless.pixels[i], 7, 1e-5F, "Cubemap seams must preserve constant radiance.");
    }
    for (unsigned y = 0; y < 16; ++y) {
        for (unsigned x = 0; x < 16; ++x) {
            faces[4].pixels[(y * 16 + x) * 4 + 1] = float(y) / 15;
        }
    }
    auto flipped = assets::environment_cube_to_latlong(faces);
    require(flipped.pixels[(std::size_t(12) * 64 + 32) * 4 + 1] > .5F && flipped.pixels[(std::size_t(19) * 64 + 32) * 4 + 1] < .5F,
            "Authored cube PNG row orientation must survive the extension's vertical flip.");

    assets::ImageBasedEnvironment environment;
    float const                   coefficient = std::sqrt(4 * std::numbers::pi_v<float>) * std::numbers::pi_v<float>;
    environment.irradiance[0] = {coefficient * 2, coefficient * 3, coefficient * 4};
    for (auto direction : {XMFLOAT3{1, 0, 0}, XMFLOAT3{0, 1, 0}, XMFLOAT3{0, 0, -1}}) {
        auto const radiance = assets::image_based_diffuse(environment, direction);
        near_value(radiance.x, 2, 1e-5F, "Diffuse SH must include the Lambertian 1/pi factor exactly once.");
        near_value(radiance.y, 3, 1e-5F, "Diffuse SH RGB must stay independent.");
    }
    environment.irradiance[2] = {1, 0, 0};
    require(assets::image_based_diffuse(environment, {0, 0, -1}).x > assets::image_based_diffuse(environment, {0, 0, 1}).x,
            "The SH source z basis must follow the same handedness conversion as the radiance map.");
    environment.source_face_size = 16;
    environment.radiance_mips = {
        seamless, assets::environment_cube_to_latlong({constant(8, {1, 0, 0}), constant(8, {1, 0, 0}), constant(8, {1, 0, 0}),
                                                       constant(8, {1, 0, 0}), constant(8, {1, 0, 0}), constant(8, {1, 0, 0})})};
    assets::validate_image_based_environment(environment);
    environment.radiance_mips[1].width = 31;
    rejected = false;
    try {
        assets::validate_image_based_environment(environment);
    } catch (std::invalid_argument const&) {
        rejected = true;
    }
    require(rejected, "Supplied roughness levels must form the declared half-resolution chain.");
    std::cout << "RGBD, cube orientation/seams, irradiance basis and supplied-mip checks passed.\n";
    return 0;
} catch (std::exception const& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
