#include "tests/support/l3_probe.h"
#include "tests/support/environment.h"
#include "tests/support/tm1_specular.h"

#include <array>
#include <cmath>
#include <numbers>
#include <iostream>

namespace {
// The only shared inputs with the shader are the material examples and
// directions. Evaluate the reciprocal BRDF without projected solid angle.
struct Direction {
    double x, y, z;
};
constexpr std::array<Direction, 5> directions{{{0, 0, 1}, {.6, 0, .8}, {0, -.8, .6}, {-.96, 0, .28}, {0, 0, -1}}};
constexpr std::array<double, 3>    albedo{.125, .5, .875};
struct Example {
    double                ior, metal, alpha, strength;
    std::array<double, 3> tint;
    bool                  unlit = false;
};
constexpr std::array<Example, 8> examples{{{1, 0, .25, 1, {1, 1, 1}},
                                           {1.5, 0, .25, 1, {1, 1, 1}},
                                           {1.5, 1, .25, 1, {1, 1, 1}},
                                           {1.5, .375, 1, 1, {1, 1, 1}},
                                           {2, 0, .25, .75, {.25, 1, .5}},
                                           {1.5, 0, .25, 1, {1, 1, 1}, true},
                                           // Zero and the authored floor must agree even at the GGX peak.
                                           {1.5, 0, .045 * .045, 1, {1, 1, 1}},
                                           {1.5, 0, .045 * .045, 1, {1, 1, 1}}}};

// Unit Fresnel GGX with height-correlated Smith masking. The visible
// normal density loses V.H under the reflection Jacobian, leaving
// D G1(V) / (4 N.V) per steradian for an accepted proposal.
struct GgxControl {
    double brdf, density;
};

GgxControl ggx_control(double alpha, double nv, double nl, double vh) {
    using std::numbers::pi;
    double nh = (nv + nl) / (2 * vh);
    auto   tan2 = [](double cosine) { return 1 / (cosine * cosine) - 1; };
    auto   lambda = [&](double cosine) { return (std::sqrt(1 + alpha * alpha * tan2(cosine)) - 1) / 2; };
    double d = 1 / (pi * std::pow(alpha * nh * nh * (1 + tan2(nh) / (alpha * alpha)), 2));
    double g = 1 / (1 + lambda(nv) + lambda(nl));
    return {d * g / (4 * nv * nl), d / (4 * nv * (1 + lambda(nv)))};
}

std::array<double, 4> opaque(Example const& m, Direction v, Direction l, unsigned c, std::array<double, 3> const& color = albedo) {
    using std::numbers::pi;
    if (m.unlit || v.z <= 0 || l.z <= 0)
        return {};
    // Half angle from the separation of the two unit directions.
    double       vh = std::sqrt((1 + v.x * l.x + v.y * l.y + v.z * l.z) / 2);
    double const response = ggx_control(m.alpha, v.z, l.z, vh).brdf;
    double       f0 = std::pow((m.ior - 1) / (m.ior + 1), 2);
    auto         schlick = [](double cosine, double base) { return base + (1 - base) * std::pow(1 - cosine, 5); };
    auto         dielectric = [&](double cosine, double tint) { return m.ior == 1 ? 0. : m.strength * schlick(cosine, f0 * tint); };
    // Every fixture has maximum tint one. The engine model applies the
    // brightest interface channel to each diffuse crossing.
    double through = (1 - dielectric(v.z, 1)) * (1 - dielectric(l.z, 1));
    return {color[c] * (1 - m.metal) * through / pi, (1 - m.metal) * dielectric(vh, m.tint[c]) * response,
            m.metal * schlick(vh, color[c]) * response, 0};
}

TEST(RendererL3Footprint, ProjectedSpecularMatchesSlopeSpace) {
    using namespace tajs::test::tm1;
    for (double r : {.045, .1, .25, .5, 1.}) {
        Example const material{1.5, 0, r * r, 1, {1, 1, 1}};
        for (auto v : directions)
            for (auto l : directions) {
                double const projected = specular({0, 0, 1}, {v.x, v.y, v.z}, {l.x, l.y, l.z}, r);
                double const reference = opaque(material, v, l, 0)[1] * l.z;
                EXPECT_NEAR(projected, reference, 1e-12 + reference * 1e-9);
            }
    }
}

TEST(RendererL3Footprint, NormalFilteringBeforeShadingChangesRadiance) {
    using namespace tajs::test::tm1;
    // Unit-area orthographic pixel with two equal-width stripes. Directions
    // are constant, so the exact pixel integral is the mean of two values.
    constexpr double     tilt = 4 * std::numbers::pi / 180;
    Vec const            a{std::sin(tilt), 0, std::cos(tilt)}, b{-a[0], 0, a[2]};
    Vec const            mean{0, 0, a[2]};
    constexpr std::array roughness{.1, .25, .5, 1.};
    constexpr std::array ratios{2459.5927304108, 5.009096061734, 1.1486773925, 1.};
    for (unsigned i = 0; i < roughness.size(); ++i) {
        double const r = roughness[i];
        for (double degrees : {0., 30., 60., 75.}) {
            double const angle = degrees * std::numbers::pi / 180;
            Vec const    v{std::sin(angle), 0, std::cos(angle)};
            for (double offset : {0., 2 * tilt}) {
                Vec const    l{std::sin(offset - angle), 0, std::cos(offset - angle)};
                auto const   response = [&](Vec n) { return specular(n, v, l, r); };
                double const integrated = .5 * (response(a) + response(b));
                double const filtered = response(mean);
                ASSERT_GT(integrated, 0);
                if (degrees == 0 && offset == 0) {
                    // Closed form at normal incidence. The ratio is
                    // (sin²(t)+r⁴cos²(t))² sqrt(r⁴+(1-r⁴)cos²(t)) / r⁸.
                    EXPECT_NEAR(filtered / integrated, ratios[i], 1e-8);
                }
                if (r == .1) {
                    // Moving the half vector onto one stripe reverses the
                    // bias. A fixed brightness adjustment cannot repair both.
                    if (offset == 0)
                        EXPECT_GT(filtered, 100 * integrated);
                    else
                        EXPECT_GT(integrated, 100 * filtered);
                }
            }
        }
    }
}

TEST(RendererL3Footprint, LengthDoesNotIdentifyDistribution) {
    using namespace tajs::test::tm1;
    // Both unresolved pairs encode exactly (0,0,.8). Interpreting that
    // texel as a scaled direction would instead give a flat surface.
    constexpr Vec mean{0, 0, .8}, view{0, 0, 1}, light{.96, 0, .28};
    auto const    integrated = [&](double x, double y) {
        Vec const a{x, y, .8}, b{-x, -y, .8};
        for (unsigned i = 0; i < 3; ++i) {
            EXPECT_DOUBLE_EQ(.5 * (a[i] + b[i]), mean[i]);
        }
        return .5 * (specular(a, view, light, .25) + specular(b, view, light, .25));
    };
    double const horizontal = integrated(.6, 0), vertical = integrated(0, .6), flat = specular(mean, view, light, .25);
    std::cout << "Same mean X=" << horizontal << " Y=" << vertical << " normalized=" << flat << '\n';
    EXPECT_GT(horizontal, 100 * vertical);
    EXPECT_GT(horizontal, 100 * flat);
}

// These are reconstruction experiments, independent of production materials.
// Four equal-area strips represent one pixel. Fit a two-point quadrature
// to the dominant slope covariance axis, retaining its orientation.
TEST(RendererL3Footprint, DistributionCandidates) {
    using namespace tajs::test::tm1;
    constexpr double rad = std::numbers::pi / 180;
    struct Pattern {
        double x, y;
    };
    constexpr std::array patterns{
        std::array<Pattern, 4>{{{-1, 0}, {-1, 0}, {1, 0}, {1, 0}}}, std::array<Pattern, 4>{{{-1, 0}, {0, 0}, {0, 0}, {1, 0}}},
        std::array<Pattern, 4>{{{-1, 0}, {-1, 0}, {-1, 0}, {1, 0}}}, std::array<Pattern, 4>{{{-1, 0}, {0, -1}, {0, 1}, {1, 0}}}};
    for (double r : {.1, .25, .5, 1.}) {
        for (bool quantized : {false, true}) {
            double                energy = 0;
            std::array<double, 3> squared{}, peak{};
            for (unsigned shape = 0; shape < patterns.size(); ++shape)
                for (double angle : {0., 30., 60., 90.}) {
                    double const       x = std::cos(angle * rad), y = std::sin(angle * rad);
                    std::array<Vec, 4> source{};
                    Vec                mean{};
                    double             sx = 0, sy = 0, xx = 0, xy = 0, yy = 0;
                    for (unsigned i = 0; i < source.size(); ++i) {
                        auto const [a, b] = patterns[shape][i];
                        double const scale = std::tan(4 * rad);
                        source[i] = unit({scale * (a * x - b * y), scale * (a * y + b * x), 1});
                        auto n = source[i];
                        if (quantized)
                            for (auto& c : n)
                                c = std::round(127.5 * (1 + c)) / 127.5 - 1;
                        n = unit(n);
                        for (unsigned c = 0; c < 3; ++c)
                            mean[c] += .25 * n[c];
                        double const u = n[0] / n[2], v = n[1] / n[2];
                        sx += .25 * u;
                        sy += .25 * v;
                        xx += .25 * u * u;
                        xy += .25 * u * v;
                        yy += .25 * v * v;
                    }
                    xx -= sx * sx;
                    xy -= sx * sy;
                    yy -= sy * sy;
                    double const gap = std::hypot(xx - yy, 2 * xy);
                    // No privileged direction for isotropic covariance.
                    double const theta = .5 * std::atan2(2 * xy, xx - yy);
                    double const spread = gap < 1e-12 ? 0 : std::sqrt(gap);
                    double const dx = spread * std::cos(theta), dy = spread * std::sin(theta);
                    double const length = std::hypot(mean[0], mean[1], mean[2]);
                    // Trial alpha-squared broadening. The two-point candidate
                    // assigns residual isotropic variance to both lobes.
                    auto const   widen = [&](double variance) { return std::pow(std::clamp(std::pow(r, 4) + variance, 0., 1.), .25); };
                    double const scalar = widen((1 - length) / length), residual = widen(std::max(0., xx + yy - gap));
                    for (double incidence : {0., 30., 60.})
                        for (double offset : {-8., -4., 0., 4., 8.}) {
                            Vec const view{std::sin(rad * incidence), 0, std::cos(rad * incidence)};
                            Vec const light{std::sin(rad * (offset - incidence)), 0, std::cos(rad * (offset - incidence))};
                            double    reference = 0;
                            for (auto n : source)
                                reference += .25 * specular(n, view, light, r);
                            energy += reference * reference;
                            double const     pair = .5 * (specular({sx + dx, sy + dy, 1}, view, light, residual) +
                                                          specular({sx - dx, sy - dy, 1}, view, light, residual));
                            std::array const estimates{specular(mean, view, light, r), specular(mean, view, light, scalar), pair};
                            for (unsigned i = 0; i < estimates.size(); ++i) {
                                ASSERT_TRUE(std::isfinite(estimates[i]));
                                double const error = std::abs(reference - estimates[i]);
                                squared[i] += error * error;
                                peak[i] = std::max(peak[i], error);
                            }
                            if (!quantized && shape == 0)
                                EXPECT_NEAR(pair, reference, 1e-9 + 1e-9 * reference);
                            // A true central mode is lost by the two-point model.
                            if (!quantized && shape == 1 && angle == 0 && r == .1 && incidence == 0 && offset == 0)
                                EXPECT_LT(pair, .1 * reference);
                        }
                }
            ASSERT_GT(energy, 0);
            std::cout << "TM1 distribution roughness=" << r << " unorm8=" << quantized;
            for (unsigned i = 0; i < squared.size(); ++i)
                std::cout << " nrmse=" << std::sqrt(squared[i] / energy) << " peak=" << peak[i];
            std::cout << '\n';
        }
    }
}

// At least one of the directions lies in the XZ plane.
double cosine(Direction a, Direction b) { return a.x * b.x + a.z * b.z; }

Direction horizon_frame(Direction mapped, Direction observer, unsigned mode) {
    if (mode == 0 || (mapped.z > 0 && (mode == 3 || cosine(mapped, observer) > 0))) {
        return mapped;
    }
    if (mode == 1 || mode == 3) {
        return {0, 0, 1};
    }
    // Positive X chart. The nearest admissible elevation above the
    // tangent is the larger of zero and the view's horizon angle.
    double const angle = std::max(0., std::atan2(-observer.x, observer.z));
    double const x = std::cos(angle), z = std::sin(angle) + 1. / 255;
    double const length = std::hypot(x, z);
    return {x / length, 0, z / length};
}

Direction unit_xz(double x, double z) {
    double const length = std::hypot(x, z);
    return {x / length, 0, z / length};
}

constexpr std::array modes{"fixed", "current", "tilt", "view_independent"};
constexpr std::array widths{.25, .5};

TEST(RendererL3OpaqueGpu, MappedFrameSelectionAndReflection) {
    constexpr Direction g{0, 0, 1}, tilted{.6, 0, .8};
    struct Pair {
        char const* name;
        Direction   mapped, light;
    };
    std::array const pairs{
        Pair{"flat", g, {-.96, 0, .28}},         Pair{"inside", tilted, unit_xz(-.8, .61)},     Pair{"outside", tilted, unit_xz(-.8, .59)},
        Pair{"oblique", tilted, {-.96, 0, .28}}, Pair{"negative", {.6, 0, -.8}, {.96, 0, .28}}, Pair{"near", unit_xz(1, .01), tilted},
        Pair{"tangent", {1, 0, 0}, tilted},      Pair{"below", tilted, {.96, 0, -.28}}};
    auto const samples = tajs::test::l3_probe("L3MappedHorizon", widths.size() * modes.size() * pairs.size() * 4);
    unsigned   offset = 0;
    for (double r : widths) {
        Example const metal{1.5, 1, r * r, 1, {1, 1, 1}};
        for (unsigned mode = 0; mode < modes.size(); ++mode) {
            for (auto const& [name, mapped, light] : pairs) {
                SCOPED_TRACE(name);
                SCOPED_TRACE(modes[mode]);
                SCOPED_TRACE(r);
                std::array const      rays{g, light};
                unsigned const        orders = light.z > 0 ? 2 : 1;
                std::array<double, 2> selected{};
                for (unsigned eye = 0; eye < orders; ++eye) {
                    auto const   normal = horizon_frame(mapped, rays[eye], mode);
                    auto const   local = [&](Direction w) { return Direction{normal.z * w.x - normal.x * w.z, 0, cosine(normal, w)}; };
                    double const expected = light.z > 0 ? opaque(metal, local(g), local(light), 0, {1, 1, 1})[2] : 0.;
                    std::array<double, 2> bare{};
                    for (unsigned swap = 0; swap < orders; ++swap) {
                        auto const& sample = samples.at(offset + 2 * eye + swap);
                        ASSERT_NEAR(sample[0], normal.x, 1e-5);
                        ASSERT_NEAR(sample[1], 0., 1e-5);
                        ASSERT_NEAR(sample[2], normal.z, 1e-5);
                        Direction const outgoing = rays[1 - swap];
                        double const    projected = expected * std::max(0., cosine(normal, outgoing));
                        EXPECT_NEAR(sample[3], projected, projected == 0 ? 0 : 1e-7 + 1e-4 * projected);
                        if (expected > 0) {
                            ASSERT_GT(sample[3], 0.);
                            double const weight = cosine({sample[0], sample[1], sample[2]}, outgoing);
                            ASSERT_GT(weight, 0.);
                            bare[swap] = sample[3] / weight;
                            EXPECT_NEAR(bare[swap], expected, 2e-7 + 1e-4 * expected);
                        }
                    }
                    EXPECT_NEAR(bare[0], bare[1], 2e-7 + 1e-4 * expected);
                    selected[eye] = bare[eye];
                }
                if (orders == 2) {
                    // Reselecting a view-dependent frame is a separate
                    // physical question. Never require a particular bias.
                    double const limit = 2e-7 + 1e-4 * std::max(selected[0], selected[1]);
                    bool const   support = (selected[0] > 0) != (selected[1] > 0);
                    bool const   reciprocal = !support && std::abs(selected[0] - selected[1]) <= limit;
                    auto const&  forward = samples.at(offset);
                    auto const&  reverse = samples.at(offset + 3);
                    if (mode == 3) {
                        EXPECT_EQ(forward[0], reverse[0]);
                        EXPECT_EQ(forward[2], reverse[2]);
                    }
                    if (mode == 0 || mode == 3 || (forward[0] == reverse[0] && forward[2] == reverse[2])) {
                        EXPECT_TRUE(reciprocal);
                    }
                    if (mapped.z == 1) {
                        // Unequal projected values must still recover one bare BRDF.
                        EXPECT_NE(forward[3], reverse[3]);
                    }
                    std::cout << "Horizon " << name << " " << modes[mode] << " r=" << r << " framesXZ=" << forward[0] << "," << forward[2]
                              << "/" << reverse[0] << "," << reverse[2] << " projected=" << forward[3] << "/" << reverse[3]
                              << " bare=" << selected[0] << "/" << selected[1] << " exchange="
                              << (reciprocal ? "matched"
                                  : support  ? "support"
                                             : "value")
                              << '\n';
                }
                offset += 4;
            }
        }
    }
}

struct Furnace {
    double accepted{}, reflected{}, geometric{};
};

// The two horizons intersect along Y. Integrate their common wedge
// directly instead of sampling half vectors or masking boundary cells.
// L = (cos(t) sin(a), sin(t), cos(t) cos(a)), dOmega = cos(t) dt da.
// Mirror the positive Y half since N and V both lie in XZ.
Furnace integrate_reflection(Direction n, Direction v, double alpha, unsigned side) {
    using std::numbers::pi;
    Furnace      sum;
    double const nv = cosine(n, v);
    if (nv <= 0) {
        return sum;
    }
    double const tilt = std::atan2(n.x, n.z);
    double const dt = .5 * pi / side;
    for (unsigned i = 0; i < side; ++i) {
        // Resolve the steep bare response at the mapped horizon when
        // measuring it against the geometric cosine instead.
        double const u = (i + .5) / side;
        double const a = tilt - .5 * pi + (pi - tilt) * u * u;
        double const da = 2 * (pi - tilt) * u / side;
        double const nl = std::cos(a - tilt), vl = v.x * std::sin(a) + v.z * std::cos(a);
        for (unsigned j = 0; j < side; ++j) {
            double const radius = std::cos((j + .5) * dt);
            double const area = 2 * da * dt * radius;
            auto const   ggx = ggx_control(alpha, nv, radius * nl, std::sqrt((1 + radius * vl) / 2));
            sum.accepted += ggx.density * area;
            sum.reflected += ggx.brdf * radius * nl * area;
            sum.geometric += ggx.brdf * radius * std::cos(a) * area;
        }
    }
    return sum;
}

TEST(RendererL3OpaqueGpu, MappedReflectionSampling) {
    constexpr unsigned  count = 32768;
    constexpr Direction g{0, 0, 1}, tilted{.6, 0, .8};
    struct View {
        char const* name;
        Direction   normal, view;
    };
    std::array const views{View{"flat", g, g},
                           View{"tilted", tilted, g},
                           View{"inside", tilted, unit_xz(-.8, .61)},
                           View{"outside", tilted, unit_xz(-.8, .59)},
                           View{"oblique", tilted, {-.96, 0, .28}},
                           View{"facing", tilted, {.96, 0, .28}},
                           View{"near", unit_xz(1, .01), g},
                           View{"tangent", {1, 0, 0}, g}};
    auto const       samples = tajs::test::l3_probe("L3MappedSampling", 2 * count * views.size() * (modes.size() - 1) * widths.size());
    unsigned         offset = 0;
    for (double r : widths) {
        for (unsigned mode = 1; mode < modes.size(); ++mode) {
            for (auto const& [name, mapped, v] : views) {
                SCOPED_TRACE(name);
                SCOPED_TRACE(modes[mode]);
                SCOPED_TRACE(r);
                auto const   n = horizon_frame(mapped, v, mode);
                double const nv = cosine(n, v);
                auto const   coarse = integrate_reflection(n, v, r * r, 256);
                auto const   ref = integrate_reflection(n, v, r * r, 512);
                ASSERT_NEAR(coarse.accepted, ref.accepted, .0005);
                ASSERT_NEAR(coarse.reflected, ref.reflected, .0005);
                ASSERT_NEAR(coarse.geometric, ref.geometric, .0005);
                unsigned accepted = 0;
                double   power = 0;
                for (unsigned i = 0; i < count; ++i) {
                    auto const& d = samples.at(offset++);
                    auto const& w = samples.at(offset++);
                    if (d[3] == 0) {
                        ASSERT_EQ(w[0], 0);
                        ASSERT_EQ(w[1], 0);
                        if (nv <= 0) {
                            ASSERT_EQ(w[2], 0);
                        }
                        continue;
                    }
                    ASSERT_EQ(d[3], 1);
                    ASSERT_GT(nv, 0);
                    ASSERT_GT(d[2], 0);
                    ASSERT_NEAR(std::hypot(d[0], d[1], d[2]), 1., 1e-5);
                    Direction const l{d[0], d[1], d[2]};
                    double const    nl = cosine(n, l);
                    ASSERT_GT(nl, 0);
                    auto const   ref_sample = ggx_control(r * r, nv, nl, std::sqrt((1 + cosine(v, l)) / 2));
                    double const projected = ref_sample.brdf * nl;
                    double const weight = projected / ref_sample.density;
                    // Both continuation and mesh-light MIS must use the
                    // unconditioned directional PDF on accepted events.
                    ASSERT_NEAR(w[0], weight, 1e-5 + .001 * weight) << i;
                    ASSERT_NEAR(w[1], ref_sample.density, 1e-5 + .001 * ref_sample.density) << i;
                    ASSERT_NEAR(w[2], projected, 1e-5 + .001 * projected) << i;
                    ASSERT_NEAR(w[3], ref_sample.density, 1e-5 + .001 * ref_sample.density) << i;
                    ++accepted;
                    power += w[0];
                }
                // A fixed Hammersley set crosses a discontinuous horizon.
                // Keep rejected proposals in both denominators.
                double const mass = double(accepted) / count;
                power /= count;
                EXPECT_NEAR(mass, ref.accepted, .003);
                EXPECT_NEAR(power, ref.reflected, .003);
                EXPECT_LE(power, 1.003);
                std::cout << "Mapped " << name << " " << modes[mode] << " r=" << r << " nv=" << nv << " rejected=" << 1 - mass
                          << " power=" << power << " reference=" << ref.reflected << " geometric=" << ref.geometric
                          << " mass_delta=" << mass - ref.accepted << '\n';
            }
        }
    }
}

TEST(RendererL3OpaqueGpu, ProjectedLobesAndReciprocity) {
    constexpr unsigned n = directions.size();
    constexpr unsigned count = examples.size() * n * n * 4;
    auto const         samples = tajs::test::l3_probe("L3Opaque", count);
    ASSERT_EQ(samples.size(), count);
    for (unsigned m = 0; m < examples.size(); ++m)
        for (unsigned v = 0; v < n; ++v)
            for (unsigned l = 0; l < n; ++l)
                for (unsigned c = 0; c < 3; ++c) {
                    auto reference = opaque(examples[m], directions[v], directions[l], c);
                    for (unsigned k = 0; k < 4; ++k) {
                        unsigned index = ((m * n + v) * n + l) * 4 + k;
                        SCOPED_TRACE(index);
                        SCOPED_TRACE(c);
                        auto const& sample = samples[index];
                        ASSERT_EQ(sample[3], 1.F);
                        double expected = reference[k] * directions[l].z;
                        double actual = sample[c];
                        EXPECT_GE(actual, 0);
                        EXPECT_NEAR(actual, expected, expected == 0 ? 0 : 1e-7 + 2e-5 * expected);
                        if (directions[l].z > 0 && directions[v].z > 0) {
                            double reverse = samples[((m * n + l) * n + v) * 4 + k][c];
                            EXPECT_NEAR(actual / directions[l].z, reverse / directions[v].z, 2e-7 + 2e-5 * reference[k]);
                        }
                    }
                }
}
} // namespace
