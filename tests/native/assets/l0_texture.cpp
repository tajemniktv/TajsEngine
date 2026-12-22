#include "engine/assets/terrain.h"
#include "engine/assets/texture_product.h"
#include "tests/support/environment.h"

#include <cstdint>
#include <array>
#include <cmath>
#include <cstring>
#include <limits>
#include <stdexcept>

namespace {
using namespace tajs;

// Compare a linear average against the two sRGB code bin boundaries.
// No inverse transfer implementation or production conversion tables are needed.
double linear_light(double code) {
    double const value = code / 255.0;
    return value <= 0.04045 ? value / 12.92 : std::pow((value + .055) / 1.055, 2.4);
}

TEST(AssetsL0Texture, SrgbCodeBinsAndLinearAlpha) {
    EXPECT_DOUBLE_EQ(linear_light(0), 0);
    EXPECT_DOUBLE_EQ(linear_light(255), 1);
    EXPECT_NEAR(linear_light(128), .21586050011389926, 1.e-14);
    ASSERT_LT(linear_light(128), .25); // Encoded midpoint is far from half the light.
    // 3x1 -> 1x1 forces the fractional-coverage path. Exercise every
    // input code, including 10 and 11 on opposite sides of the toe.
    for (unsigned i = 0; i < 256; ++i) {
        SCOPED_TRACE(i);
        auto const            v = static_cast<std::uint8_t>(i);
        core::RgbaImage const image{3, 1, {0, 0, v, 0, v, 0, v, v, 255, v, v, 255}};
        auto const product = assets::build_texture_product(image, {.color_space = assets::TextureColorSpace::SRgb}, {.enabled = false});
        ASSERT_EQ(product.bytes.size(), 16U);
        std::array const mean{(1.0 + linear_light(i)) / 3.0, linear_light(i) / 3.0, linear_light(i)};
        for (unsigned channel = 0; channel < 3; ++channel) {
            double const code = product.bytes.at(12 + channel);
            EXPECT_GE(mean[channel], linear_light(code - .5));
            EXPECT_LT(mean[channel], linear_light(code + .5));
        }
        EXPECT_EQ(product.bytes.at(15), (256U + i) / 3U);
    }
}

TEST(AssetsL0Texture, SrgbPowerOfTwoCapPreservesRoundingBoundaries) {
    // Red and green means lie just below the 152.5 boundary. Blue
    // straddles the linear toe's 4.5 tie. Alpha stays linear.
    core::RgbaImage const image{2, 2, {78, 136, 4, 0, 14, 13, 5, 0, 255, 221, 4, 255, 119, 147, 5, 255}};
    for (unsigned c = 0; c < 2; ++c) {
        double mean = 0;
        for (unsigned pixel = 0; pixel < 4; ++pixel)
            mean += linear_light(image.pixels[4 * pixel + c]) / 4;
        ASSERT_GT(mean, linear_light(151.5));
        ASSERT_LT(mean, linear_light(152.5));
    }
    for (unsigned cap : {0U, 1U}) {
        auto const product = assets::build_texture_product(image, {.color_space = assets::TextureColorSpace::SRgb, .max_dimension = cap},
                                                           {.enabled = false});
        ASSERT_EQ(product.mips.size(), cap ? 1U : 2U);
        auto const offset = product.mips.back().offset;
        EXPECT_EQ(product.bytes.at(offset), 152U);
        EXPECT_EQ(product.bytes.at(offset + 1), 152U);
        EXPECT_EQ(product.bytes.at(offset + 2), 5U);
        EXPECT_EQ(product.bytes.at(offset + 3), 128U);
    }
}

std::array<double, 4> float_texel(assets::TextureProduct const& product, unsigned level, unsigned x) {
    auto const            offset = product.mips.at(level).offset + 4 * sizeof(float) * x;
    std::array<double, 4> result{};
    for (unsigned c = 0; c < result.size(); ++c) {
        float      value{};
        auto const index = offset + c * sizeof(float);
        if (index + sizeof(float) > product.bytes.size())
            throw std::out_of_range("Incomplete float texel");
        std::memcpy(&value, product.bytes.data() + index, sizeof(float));
        result[c] = value;
    }
    return result;
}

TEST(AssetsL0Texture, OddImpulseFootprintsPreserveEnergyAndSignedRange) {
    // 5x3 -> 2x1 splits the middle column equally. Each footprint is 7.5
    // source texels. The four channels isolate the shared impulse, a corner,
    // a signed ramp and a constant above display white.
    core::LinearImage image{5, 3, {}};
    for (int i = 0; i < 15; ++i)
        image.pixels.insert(image.pixels.end(), {i == 7 ? 15.F : 0.F, i == 14 ? -15.F : 0.F, float(i - 7), 8.F});
    auto const product = assets::build_hdr_texture_product(image, true);
    ASSERT_EQ(product.mips.size(), 3U);
    EXPECT_EQ(float_texel(product, 1, 0), (std::array<double, 4>{1, 0, -1.2F, 8}));
    EXPECT_EQ(float_texel(product, 1, 1), (std::array<double, 4>{1, -2, 1.2F, 8}));
    EXPECT_EQ(float_texel(product, 2, 0), (std::array<double, 4>{1, -1, 0, 8}));
    auto const capped = assets::build_hdr_texture_product(image, false, 1);
    ASSERT_EQ(capped.mips.size(), 1U);
    EXPECT_EQ(float_texel(capped, 0, 0), (std::array<double, 4>{1, -1, 0, 8}));
    for (float invalid : {std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity()}) {
        image.pixels.back() = invalid;
        EXPECT_THROW(assets::build_hdr_texture_product(image, true), std::invalid_argument);
    }
}

TEST(AssetsL0Texture, FilteringAndHemisphereReconstructionDoNotCommute) {
    // Encoded (0,0,1) and (4/5,0,3/5). Linear filtering retains the
    // shortened mean vector. Reconstructing positive Z assumes unit length.
    core::LinearImage const image{2, 1, {.5F, .5F, 1.F, 1.F, .9F, .5F, .8F, 1.F}};
    auto const              mip = float_texel(assets::build_hdr_texture_product(image, true), 1, 0);
    double const            x = 2 * mip[0] - 1;
    double const            z = 2 * mip[2] - 1;
    EXPECT_NEAR(x, .4, 1.e-7);
    EXPECT_NEAR(z, .8, 1.e-7);
    EXPECT_NEAR(std::hypot(x, z), std::sqrt(.8), 1.e-7);
    EXPECT_NEAR(std::atan2(x, z) - std::asin(x), .052130762933318, 1.e-7);
}

TEST(AssetsL0Texture, HeightmapBilinearReproducesMixedPolynomialAtGridEndpointsAndInterior) {
    // This CPU sampler uses endpoints at u,v = 0 and 1, unlike material UV texel centres.
    assets::TerrainSource settings;
    settings.columns = 5;
    settings.rows = 3;
    core::LinearImage const image{2, 2, {0, 0, 0, 1, .25F, .25F, .25F, 1, .5F, .5F, .5F, 1, 1, 1, 1, 1}};
    auto const              result = assets::terrain_from_heightmap(settings, image);
    for (unsigned row = 0; row < 3; ++row) {
        for (unsigned col = 0; col < 5; ++col) {
            double const u = col / 4.0;
            double const v = row / 2.0;
            EXPECT_DOUBLE_EQ(result.heights.at(5 * row + col), (u + 2 * v + u * v) / 4);
        }
    }
}
} // namespace
