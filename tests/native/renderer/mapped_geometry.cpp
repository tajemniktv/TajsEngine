#include "tests/support/l3_probe.h"
#include "tests/support/mapped_reflection.h"
#include "tests/support/primary_cases.h"
#include "tests/support/render_fixture.h"
#include "engine/platform/pfm_image.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <iostream>
#include <numbers>
#include <span>
#include <vector>

namespace {
using namespace tajs;
using namespace tajs::test::reflection;
using renderer::HemisphereCorrection;

// In the reference, +Z points out of the opening. The left wall runs
// from (-4,0) to (0,-3) in XZ. Reflect X for the right wall. Each wall
// has area 5 per unit length along Y, for an opening of area 8.
constexpr Direction  flat{0, 0, 1}, slope{.6, 0, .8}, grazing{.96, 0, .28};
constexpr double     area = 5. / 8;
constexpr std::array policies{HemisphereCorrection::Current, HemisphereCorrection::Tilt, HemisphereCorrection::ViewIndependent};
constexpr std::array widths{.25, .5};

Direction across(Direction w, double sign) { return {sign * w.x, w.y, w.z}; }

// The unclipped projected width in units of one period. Both the eye
// and light see an interval starting at the crest, so their intersection
// ends at the earlier cut. The adjacent periods lie below the exit plane.
double projected(Direction w) { return area * std::max(0., cosine(slope, w)) / w.z; }
double exposed(Direction w) {
    double const width = projected(w);
    return width > 0 ? std::min(1., 1 / width) : 0.;
}

double response(Direction n, Direction v, Direction l, double alpha, double length = 1.) {
    double const nv = cosine(n, v), nl = cosine(n, l);
    if (nv <= 0 || nl <= 0) {
        return 0.;
    }
    // Only the software guide replay uses a nonunit vector. Recover the
    // half angle in its unit frame. The transverse GGX denominator
    // scales by length squared before squaring again. Smith uses the
    // actual stored cosines. The ideal comparison always uses unit N.
    double const length2 = length * length;
    return nl * ggx_control(alpha, nv, nl, length * std::sqrt((1 + cosine(v, l)) / 2)).brdf / (length2 * length2);
}

double opening(Direction v, Direction l, double alpha) {
    double sum = 0;
    for (double sign : {1., -1.}) {
        auto const eye = across(v, sign), light = across(l, sign);
        sum += projected(eye) * std::min(exposed(eye), exposed(light)) * response(slope, eye, light, alpha);
    }
    return sum;
}

struct Pair {
    char const* name;
    Direction   view, light;
};
std::array const pairs{Pair{"normal", flat, flat},
                       Pair{"inside", flat, unit_xz(.8, .61)},
                       Pair{"outside", flat, unit_xz(.8, .59)},
                       Pair{"shadow", flat, grazing},
                       Pair{"masked", grazing, flat},
                       Pair{"correlated", grazing, grazing},
                       Pair{"opposed", grazing, across(grazing, -1)},
                       Pair{"mirror", slope, slope}};

TEST(RendererMappedGeometry, JointVisibility) {
    // At P(u)=(-4+4u,-3u) solve P+tW=(4s,-3+3s) against the opposite
    // segment. This does not use either projected width or interval.
    auto const clear = [](double u, Direction w) {
        if (3 * w.x + 4 * w.z <= 0) {
            return false;
        }
        double const det = 3 * w.x - 4 * w.z;
        if (det <= 0) {
            return true;
        }
        double const t = 24 * (1 - u) / det;
        double const s = (-4 + 4 * u + t * w.x) / 4;
        return s < 0 || s > 1;
    };
    constexpr unsigned cells = 8192;
    for (auto const& [name, v, l] : pairs) {
        SCOPED_TRACE(name);
        double total = 0;
        for (double sign : {1., -1.}) {
            auto const   eye = across(v, sign), light = across(l, sign);
            double const visible = exposed(eye), lit = exposed(light);
            total += projected(eye) * visible;
            unsigned eyes = 0, lights = 0, both = 0;
            for (unsigned i = 0; i < cells; ++i) {
                double const u = (i + .5) / cells;
                bool const   a = clear(u, eye), b = clear(u, light);
                eyes += a;
                lights += b;
                both += a && b;
            }
            EXPECT_NEAR(double(eyes) / cells, visible, 2. / cells);
            EXPECT_NEAR(double(lights) / cells, lit, 2. / cells);
            EXPECT_NEAR(double(both) / cells, std::min(visible, lit), 2. / cells);
        }
        EXPECT_NEAR(total, 1., 1e-9);
        for (double r : widths) {
            double const f = opening(v, l, r * r) / l.z;
            EXPECT_NEAR(f, opening(l, v, r * r) / v.z, 1e-9 * std::max(1., f));
        }
    }
    // A product of marginal fractions double-counts the same blocker.
    double const visible = exposed(grazing);
    EXPECT_NEAR(visible, .56, 1e-9);
    EXPECT_GT(visible - visible * visible, .2);
    EXPECT_NEAR(projected(grazing) * visible, 1., 1e-9);
    EXPECT_EQ(opening(grazing, across(grazing, -1), .25), 0.);
}

struct VertexXZ {
    double x, z;
};

// A ray from the segment must clear every vertex ahead of it. Intersect
// the allowed parameter intervals on the actual polyline. With all crests
// at z=0 a ray that clears the last crest also clears the next period.
struct Interval {
    double begin = 0., end = 1.;
    double length() const { return std::max(0., end - begin); }
};

struct Measurement {
    double projected{}, density{};
};

Measurement trace_profile(std::span<VertexXZ const> profile, Direction v, Direction l, double alpha) {
    if (v.z <= 0 || l.z <= 0)
        return {};
    Measurement result;
    double      total = 0;
    for (size_t i = 1; i < profile.size(); ++i) {
        auto const      a = profile[i - 1], b = profile[i];
        double const    dx = b.x - a.x, dz = b.z - a.z, size = std::hypot(dx, dz);
        Direction const n{-dz / size, 0, dx / size};
        auto const      clip = [&](Interval& interval, Direction w) {
            // At a vertex ahead, the signed clearance times |w.x|
            // varies linearly over the segment.
            for (auto const point : profile) {
                if ((w.x > 0 && point.x > b.x) || (w.x < 0 && point.x < a.x)) {
                    auto const   clearance = [&](VertexXZ p) { return std::abs(w.x) * (p.z - point.z) + w.z * std::abs(point.x - p.x); };
                    double const left = clearance(a), right = clearance(b);
                    if (left <= 0 && right <= 0) {
                        interval.end = 0;
                    } else if (left < 0) {
                        interval.begin = std::max(interval.begin, left / (left - right));
                    } else if (right < 0) {
                        interval.end = std::min(interval.end, left / (left - right));
                    }
                }
            }
        };
        double const nv = cosine(n, v), nl = cosine(n, l);
        if (nv <= 0)
            continue;
        Interval visible;
        clip(visible, v);
        double const width = size * nv / ((profile.back().x - profile.front().x) * v.z);
        total += width * visible.length();
        if (nl > 0) {
            auto const ggx = ggx_control(alpha, nv, nl, std::sqrt((1 + cosine(v, l)) / 2));
            result.density += width * visible.length() * ggx.density;
            clip(visible, l);
            result.projected += width * visible.length() * nl * ggx.brdf;
        }
    }
    EXPECT_NEAR(total, 1., 1e-10);
    return result;
}

double tolerance(double value) { return value == 0 ? 0 : .001 * std::abs(value) + 1e-5; }

constexpr VertexXZ groove[]{{0, 0}, {4, -3}, {8, 0}};
std::array const   views{flat, slope, unit_xz(.8, .61), unit_xz(.8, .59), grazing};

TEST(RendererMappedGeometryGpu, FacetDirections) {
    constexpr VertexXZ              unequal[]{{0, 0}, {4, -3}, {6.25, 0}}, plane[]{{0, 0}, {8, 0}};
    constexpr VertexXZ              valley[]{{0, 0}, {4, -3}, {8, -3}, {12, 0}}, crest[]{{0, 0}, {2, 0}, {6, -3}, {10, 0}, {12, 0}};
    std::span<VertexXZ const> const profiles[]{groove, unequal, plane, valley};
    auto                            directions = std::vector<Pair>(pairs.begin(), pairs.end());
    directions.push_back({"tangent", flat, {1, 0, 0}});
    directions.push_back({"below", flat, {0, 0, -1}});
    auto const samples =
        test::l3_probe("L3FacetDirections", static_cast<unsigned>(directions.size() * widths.size() * std::size(profiles)));
    unsigned offset = 0;
    for (double r : widths) {
        for (auto profile : profiles) {
            for (auto const& [name, v, l] : directions) {
                SCOPED_TRACE(std::format("r={} width={} {}", r, profile.back().x, name));
                auto const& value = samples.at(offset++);
                if (l.z > 0) {
                    double const bare = value[0] / l.z;
                    EXPECT_NEAR(bare, value[2] / v.z, tolerance(bare));
                }
                if (profile.data() == valley) {
                    // Same areas and normals, opposite visibility of the strip.
                    // Neither profile can be inferred from the pooled footprint.
                    if (v.z == grazing.z && l.x == -grazing.x) {
                        double const dark = trace_profile(valley, v, l, r * r).projected;
                        double const bright = trace_profile(crest, v, l, r * r).projected;
                        double const planar = response(flat, v, l, r * r);
                        EXPECT_EQ(dark, 0.);
                        EXPECT_NEAR(bright / planar, 1. / 3, 1e-10);
                        EXPECT_NEAR(value[0] / planar, 7. / 32, .001);
                        std::cout << std::format("Terrace r={} valley={} pooled={} crest={} flat={}\n", r, dark, value[0], bright, planar);
                    }
                    continue;
                }
                auto const forward = trace_profile(profile, v, l, r * r), reverse = trace_profile(profile, l, v, r * r);
                EXPECT_NEAR(value[0], forward.projected, tolerance(forward.projected));
                EXPECT_NEAR(value[1], forward.density, tolerance(forward.density));
                EXPECT_NEAR(value[2], reverse.projected, tolerance(reverse.projected));
                EXPECT_NEAR(value[3], reverse.density, tolerance(reverse.density));
            }
        }
    }
}

TEST(RendererMappedGeometryGpu, ReliefVisibility) {
    // At depth one each rim cuts one unit off the floor. The two
    // arrangements preserve area and each one-way fraction by normal.
    constexpr VertexXZ equal[]{{0, 0}, {1, -1}, {3, -1}, {4, 0}, {5, -1}, {7, -1}, {8, 0}};
    constexpr VertexXZ shifted[]{{0, 0}, {1, -1}, {2, -1}, {3, 0}, {4, -1}, {7, -1}, {8, 0}};
    auto const         v = unit_xz(2, 1), l = across(v, -1);
    constexpr unsigned count = 1024;
    auto const         values = test::l3_probe("L3ReliefProfile", 8 * count);
    // Opposed directions leave only [5,6] on the second floor in
    // common. Rows 2 and 3 swap roughness there and on [1,2], which
    // receives no joint illumination. Only the common patch contributes.
    double glossy_response = 0, pooled = 0;
    for (unsigned row = 0; row < 4; ++row) {
        SCOPED_TRACE(row);
        std::span<VertexXZ const> const profile = row == 0 ? std::span(equal) : std::span(shifted);
        double const                    alpha = row == 2 ? .0625 : .25;
        double const                    planar = response(flat, v, l, alpha);
        double const                    expected = trace_profile(profile, v, l, alpha).projected;
        std::array<double, 3>           eye{}, light{};
        std::array<double, 13>          windows{};
        double                          joint = 0, average = 0, misplaced = 0, floor_response = 0;
        unsigned                        glossy = 0;
        for (unsigned j = 0; j < count; ++j) {
            double const   x = 8. * (j + .5) / count;
            auto const&    sample = values.at(2 * (row * count + j));
            auto const&    material = values.at(2 * (row * count + j) + 1);
            auto const     edge = std::ranges::lower_bound(profile, x, {}, &VertexXZ::x);
            double const   rise = edge->z - (edge - 1)->z;
            unsigned const group = rise < 0 ? 0 : rise > 0 ? 2 : 1;
            if (group == 1) {
                glossy += material[0] == .25F;
                floor_response += 2. * material[1] / count;
            }
            eye[group] += sample[0] / count;
            light[group] += sample[1] / count;
            bool const both = sample[0] > 0 && sample[1] > 0;
            ASSERT_EQ(both, row != 0 && x > 5 && x < 6);
            ASSERT_NEAR(sample[2], both ? planar : 0., both ? tolerance(planar) : 0.);
            joint += both ? 1. / count : 0.;
            average += sample[2] / count;
            // Each window spans one unit at the opening.
            for (unsigned i = 0; i < windows.size(); ++i) {
                double const start = 4. + .25 * i;
                if (sample[3] >= start && sample[3] < start + 1) {
                    windows[i] += 8. * sample[2] / count;
                }
            }
            if (x >= 7.) {
                misplaced += 8. * sample[2] / count;
            }
        }
        EXPECT_EQ(eye, (std::array<double, 3>{.75, .25, 0}));
        EXPECT_EQ(light, (std::array<double, 3>{0, .25, .75}));
        EXPECT_EQ(joint, row == 0 ? 0. : .125);
        if (row == 0) {
            double const a = 2 * eye[1], b = 2 * light[1];
            EXPECT_GT(a * b - 2 * joint, .2);
            EXPECT_GT(std::min(a, b) - 2 * joint, .4);
        }
        // Preserve the floor histogram but break the association of the
        // local lobe with visibility. The same mean cannot fit both swaps.
        EXPECT_EQ(glossy, row >= 2 ? count / 8 : 0u);
        if (row == 2) {
            glossy_response = average;
            pooled = joint * floor_response;
        } else if (row == 3) {
            EXPECT_NEAR(joint * floor_response, pooled, 1e-6);
            EXPECT_GT(glossy_response, pooled);
            EXPECT_GT(pooled, average);
        }
        EXPECT_NEAR(average, expected, tolerance(expected));
        for (unsigned i = 0; i < windows.size(); ++i) {
            double const target = row == 0 ? 0. : std::max(0., .25 * i - 2.) * planar;
            EXPECT_NEAR(windows[i], target, tolerance(target));
        }
        if (row != 0) {
            EXPECT_GT(windows.back() - misplaced, .99 * planar);
        }
        std::cout << std::format("Relief row={} floor eye={} light={} joint={} mean={} last={} no_offset={} pooled={}\n", row, 2 * eye[1],
                                 2 * light[1], 2 * joint, average, windows.back(), misplaced, joint * floor_response);
    }
}

struct Travel {
    double x, y;
    double length() const { return std::sqrt(1 + x * x + y * y); }
};

struct Aperture {
    double reflected{}, joint_floor{};
};

// Shoot rays down through the opening. Clip against z >= -1 and the
// four supporting planes. The first intersection supplies the frame.
// This integrates over the eye, unlike the GPU's horizontal chart.
Aperture aperture_rays(Travel v, Travel l, unsigned side) {
    double const view = v.length(), light = l.length();
    double const vh = std::sqrt(.5 * (1 + (1 + v.x * l.x + v.y * l.y) / (view * light)));
    Aperture     sum;
    for (unsigned j = 0; j < side; ++j) {
        for (unsigned i = 0; i < side; ++i) {
            // Stagger the two axes to avoid ties along the creases.
            double const x = 4. * (i + .5) / side, y = 4. * (j + .375) / side;
            double       depth = 1;
            Travel       slope{};
            auto const   limit = [&](double distance, double rate, Travel wall) {
                if (rate * depth > distance) {
                    depth = distance / rate;
                    slope = wall;
                }
            };
            limit(x, 1 + v.x, {1, 0});
            limit(4 - x, 1 - v.x, {-1, 0});
            limit(y, 1 + v.y, {0, 1});
            limit(4 - y, 1 - v.y, {0, -1});
            // Test the segment to the light against the same four
            // boundaries. Endpoints suffice inside this convex cavity.
            double const dx = (l.x - v.x) * depth, dy = (l.y - v.y) * depth;
            if (dx < -x || dx > 4 - x || dy < -y || dy > 4 - y) {
                continue;
            }
            double const nv = (1 + slope.x * v.x + slope.y * v.y) / (view * slope.length());
            double const nl = (1 + slope.x * l.x + slope.y * l.y) / (light * slope.length());
            if (nl > 0) {
                sum.reflected += nl * ggx_control(.25, nv, nl, vh).brdf;
                sum.joint_floor += depth == 1 ? 1 : 0;
            }
        }
    }
    return {sum.reflected / (side * side), sum.joint_floor / (side * side)};
}

TEST(RendererMappedGeometryGpu, SquareRelief) {
    constexpr Travel                    x{2, 0}, y{0, 2}, short_y{0, 1.5};
    constexpr Travel                    eyes[]{x, y, y, x, short_y, {}}, lights[]{y, x, {-2, 0}, short_y, x, {2, 2}};
    constexpr unsigned                  cells = 512 * 512;
    auto const                          samples = test::l3_probe("L3ReliefSquare", std::size(eyes) * cells);
    std::array<double, std::size(eyes)> bare{};
    for (unsigned row = 0; row < bare.size(); ++row) {
        SCOPED_TRACE(row);
        auto const            coarse = aperture_rays(eyes[row], lights[row], 512);
        auto const            ref = aperture_rays(eyes[row], lights[row], 1024);
        std::array<double, 4> sum{};
        for (unsigned i = 0; i < cells; ++i) {
            auto const& value = samples.at(row * cells + i);
            for (unsigned k = 0; k < 4; ++k) {
                sum[k] += value[k] / cells;
            }
        }
        EXPECT_NEAR(sum[0], 1., .003);
        EXPECT_NEAR(sum[1], 1., .003);
        EXPECT_NEAR(ref.joint_floor, coarse.joint_floor, .003);
        EXPECT_NEAR(sum[3], ref.joint_floor, .003);
        EXPECT_NEAR(ref.reflected, coarse.reflected, .005 * ref.reflected + .0001);
        EXPECT_NEAR(sum[2], ref.reflected, .005 * ref.reflected + .0001);
        bare[row] = sum[2] * lights[row].length();
        if (row == 0) {
            // Half the floor sees the eye. Ignoring the Y rim would
            // leave all of that half lit, twice the joint area.
            EXPECT_NEAR(sum[3], 1. / 16, .003);
            EXPECT_GT(1. / 8 - sum[3], .05);
        }
        std::cout << std::format("Square row={} floor={} gpu={} reference={} bare={}\n", row, sum[3], sum[2], ref.reflected, bare[row]);
    }
    EXPECT_NEAR(bare[0], bare[1], .005 * bare[0] + .0001);
    EXPECT_NEAR(bare[0], bare[2], .005 * bare[0] + .0001);
    EXPECT_NEAR(bare[3], bare[4], .005 * bare[3] + .0001);
}

struct DiffuseBudget {
    double first{}, second{}, escaped{}, absorbed{}, pending{};
};

// Diffuse exchange in the original infinitely long 3:4 groove under
// uniform overhead illumination. By symmetry one row of strips represents
// both walls. Each strip starts with an equal share of incident power.
DiffuseBudget diffuse_groove(double albedo, unsigned strips) {
    // In strip units the wall points are (-.8u,.6u) and (.8v,.6v).
    // Integrating cosines / (pi * distance^2) along the extrusion gives
    // .96^2 uv / (2 D^3) = -0.5 d^2 D / du dv for section distance D.
    auto const          distance = [](double u, double v) { return std::sqrt(u * u + .56 * u * v + v * v); };
    std::vector<double> transfer(strips * strips), escape(strips, 1.);
    for (unsigned i = 0; i < strips; ++i) {
        for (unsigned j = 0; j < strips; ++j) {
            double const fraction = .5 * (distance(i + 1, j) + distance(i, j + 1) - distance(i, j) - distance(i + 1, j + 1));
            EXPECT_GE(fraction, 0.);
            transfer[i * strips + j] = fraction;
            escape[i] -= fraction;
        }
        EXPECT_GT(escape[i], 0.);
    }
    DiffuseBudget       result;
    std::vector<double> incident(strips, 1. / strips), next(strips);
    for (unsigned bounce = 0; bounce < 32; ++bounce) {
        std::ranges::fill(next, 0.);
        double exits = 0;
        for (unsigned i = 0; i < strips; ++i) {
            result.absorbed += (1 - albedo) * incident[i];
            double const flux = albedo * incident[i];
            exits += flux * escape[i];
            for (unsigned j = 0; j < strips; ++j) {
                next[j] += flux * transfer[i * strips + j];
            }
        }
        if (bounce == 0) {
            result.first = exits;
        } else if (bounce == 1) {
            result.second = exits;
        }
        result.escaped += exits;
        incident.swap(next);
    }
    for (auto flux : incident) {
        result.pending += flux;
    }
    return result;
}

TEST(RendererMappedGeometry, DiffuseInterreflection) {
    // Independently integrate the cosine-weighted sector subtended by
    // the opposite wall. At fractional distance u from the valley, its
    // limits are the downward tangent and the direction to the far crest.
    double             second = 0;
    constexpr unsigned cells = 8192;
    for (unsigned i = 0; i < cells; ++i) {
        double const u = (i + .5) / cells;
        double const dx = 4 * (1 + u), dz = 3 * (1 - u);
        double const hit = .5 * (1 - (.8 * dx - .6 * dz) / std::hypot(dx, dz));
        // Reciprocity gives the same fraction of uniform first-bounce
        // illumination received here. The rest of the sky permits exit.
        second += hit * (1 - hit) / cells;
    }
    for (double rho : {0., .8, 1.}) {
        auto const coarse = diffuse_groove(rho, 64), fine = diffuse_groove(rho, 128);
        EXPECT_NEAR(fine.first, .8 * rho, 1e-9);
        EXPECT_NEAR(fine.second, rho * rho * second, .0001);
        EXPECT_NEAR(fine.escaped, coarse.escaped, .0001);
        EXPECT_NEAR(fine.escaped + fine.absorbed + fine.pending, 1., 1e-9);
        EXPECT_LT(fine.pending, 1e-9);
        if (rho == 0 || rho == 1) {
            EXPECT_NEAR(fine.escaped, rho, 1e-9);
        } else {
            EXPECT_GT(fine.escaped, fine.first + fine.second);
            EXPECT_LT(fine.escaped, rho);
        }
        std::cout << std::format("Diffuse rho={} first={} second={} escaped={} absorbed={} pending={}\n", rho, fine.first, fine.second,
                                 fine.escaped, fine.absorbed, fine.pending);
    }
}

struct Energy {
    double                local{}, intercepted{}, escape{}, furnace{}, planar{}, accepted{}, mean_x{}, mean_z{}, downward{};
    std::array<double, 3> mapped_power{}, mapped_furnace{};
};

// Keep incident direction V fixed for a power measurement. For the
// white environment keep the eye at V instead. A flat patch receives
// V.z units of power and projects W.z toward an observer at W.
// These two integrals need not agree for a mapped approximation.
Energy integrate(Direction v, double alpha, unsigned side) {
    using std::numbers::pi;
    Energy e;
    // Split azimuth about Y at both facet horizons and the opening.
    // The last band points down inside the groove and cannot escape.
    double const     cut = std::atan2(4., 3.);
    std::array const edges{-.5 * pi, -cut, cut, .5 * pi, pi - cut};
    for (double sign : {1., -1.}) {
        Direction const eye = across(v, sign);
        double const    aperture = projected(eye), visible = exposed(eye);
        for (unsigned band = 0; band + 1 < edges.size(); ++band) {
            double const span = edges[band + 1] - edges[band];
            for (unsigned i = 0; i < side; ++i) {
                double const    u = (i + .5) * pi / side;
                double const    a = edges[band] + span * (1 - std::cos(u)) * .5;
                double const    da = span * std::sin(u) * .5 * pi / side;
                Direction const axis{std::sin(a), 0, std::cos(a)};
                bool const      above = axis.z > 0;
                double const    escape = above ? std::min(visible, exposed(axis)) : 0.;
                for (unsigned j = 0; j < side; ++j) {
                    // Mirror the two halves in Y. Concentrate samples at Y=0
                    // to resolve the narrow GGX peak at grazing incidence.
                    double const    t = (j + .5) / side;
                    double const    rho = std::cos(.5 * pi * t * t);
                    double const    solid = 2 * da * rho * pi * t / side;
                    Direction const w{axis.x * rho, std::sin(.5 * pi * t * t), axis.z * rho};
                    double const    reflected = aperture * response(slope, eye, w, alpha) * solid;
                    e.local += visible * reflected;
                    e.intercepted += (visible - escape) * reflected;
                    if (!above) {
                        e.downward += visible * reflected;
                        continue;
                    }
                    double const weight = solid * w.z / eye.z;
                    double const nv = cosine(slope, eye), nl = cosine(slope, w);
                    if (nv > 0 && nl > 0) {
                        auto const   ggx = ggx_control(alpha, nv, nl, std::sqrt((1 + cosine(eye, w)) / 2));
                        double const mass = solid * aperture * visible * ggx.density;
                        e.accepted += mass;
                        e.mean_x += sign * w.x * mass;
                        e.mean_z += w.z * mass;
                    }
                    e.escape += projected(w) * escape * response(slope, w, eye, alpha) * weight;
                    e.furnace += escape * reflected;
                    if (sign > 0) {
                        e.planar += response(flat, w, eye, alpha) * weight;
                    }
                    for (unsigned k = 0; k < policies.size(); ++k) {
                        e.mapped_power[k] += .5 * weight * response(horizon_frame(slope, w, k + 1), w, eye, alpha);
                        e.mapped_furnace[k] += .5 * solid * response(horizon_frame(slope, eye, k + 1), eye, w, alpha);
                    }
                }
            }
        }
    }
    return e;
}

TEST(RendererMappedGeometry, FirstReflectionEnergy) {
    for (double r : widths) {
        for (auto v : views) {
            SCOPED_TRACE(std::format("r={} incident cosine={}", r, v.z));
            auto const coarse = integrate(v, r * r, 128);
            auto const e = integrate(v, r * r, 256);
            EXPECT_NEAR(e.planar, coarse.planar, .001);
            EXPECT_NEAR(e.accepted, coarse.accepted, .001);
            EXPECT_NEAR(e.downward, coarse.downward, .001);
            EXPECT_NEAR(e.mean_x, coarse.mean_x, .001);
            EXPECT_NEAR(e.mean_z, coarse.mean_z, .001);
            EXPECT_NEAR(e.local, coarse.local, .001);
            EXPECT_NEAR(e.intercepted, coarse.intercepted, .001);
            EXPECT_NEAR(e.escape, coarse.escape, .001);
            EXPECT_NEAR(e.furnace, coarse.furnace, .001);
            EXPECT_NEAR(e.local, e.escape + e.intercepted, 1e-9);
            EXPECT_NEAR(e.escape, e.furnace, 1e-9);
            EXPECT_GE(e.escape, 0.);
            EXPECT_GE(e.intercepted, 0.);
            EXPECT_LE(e.local, 1.001);
            std::cout << std::format("Groove r={} z={} local={} blocked={} escape={} furnace={}", r, v.z, e.local, e.intercepted, e.escape,
                                     e.furnace);
            for (unsigned k = 0; k < policies.size(); ++k) {
                EXPECT_NEAR(e.mapped_power[k], coarse.mapped_power[k], .001);
                EXPECT_NEAR(e.mapped_furnace[k], coarse.mapped_furnace[k], .001);
                std::cout << std::format(" {}={}/{}", renderer::hemisphere_names[static_cast<unsigned>(policies[k])], e.mapped_power[k],
                                         e.mapped_furnace[k]);
            }
            std::cout << '\n';
        }
    }
}

TEST(RendererMappedGeometryGpu, OutgoingPower) {
    // Uniform solid angle in the opening frame, independent of the
    // wall-aligned quadrature. The shader already projects the light.
    // Finer cosine spacing resolves the peak near the opening normal.
    constexpr unsigned elevations = 4096, azimuths = 384;
    auto const         samples = test::l3_probe("L3OpeningPower", widths.size() * elevations * azimuths);
    auto const         facets = test::l3_probe("L3FacetPower", widths.size() * elevations * azimuths);
    unsigned           offset = 0;
    for (double r : widths) {
        SCOPED_TRACE(r);
        auto const            ref = integrate(grazing, r * r, 256);
        std::array<double, 4> power{};
        double                outgoing = 0, furnace = 0, mass = 0;
        for (unsigned j = 0; j < elevations; ++j) {
            double const cosine_out = (j + .5) / elevations;
            for (unsigned i = 0; i < azimuths; ++i) {
                auto const& candidate = facets.at(offset);
                ASSERT_GE(candidate[0], 0.);
                ASSERT_GE(candidate[2], 0.);
                ASSERT_GE(candidate[3], 0.);
                outgoing += candidate[0] * cosine_out / grazing.z;
                furnace += candidate[2];
                mass += candidate[3];
                auto const& value = samples.at(offset++);
                for (unsigned k = 0; k < 4; ++k) {
                    ASSERT_GE(value[k], 0.);
                    power[k] += value[k] * cosine_out;
                }
            }
        }
        for (auto& p : power) {
            p *= 2 * std::numbers::pi / (elevations * azimuths * grazing.z);
        }
        constexpr double solid = 2 * std::numbers::pi / (elevations * azimuths);
        EXPECT_NEAR(outgoing * solid, ref.escape, .003);
        EXPECT_NEAR(furnace * solid, ref.furnace, .003);
        EXPECT_NEAR(mass * solid, ref.accepted, .003);
        EXPECT_LE(outgoing * solid, 1.003);
        EXPECT_LE(furnace * solid, 1.003);
        std::cout << std::format("Facets r={} power={} furnace={} mass={}\n", r, outgoing * solid, furnace * solid, mass * solid);
        EXPECT_NEAR(power[0], ref.planar, .003);
        EXPECT_LE(power[0], 1.001);
        EXPECT_GT(std::abs(power[0] * grazing.z - ref.planar), .1);
        for (unsigned k = 0; k < policies.size(); ++k) {
            EXPECT_NEAR(power[k + 1], ref.mapped_power[k], .003);
        }
        std::cout << std::format("Outgoing r={} flat={} current={} tilt={} view_independent={}\n", r, power[0], power[1], power[2],
                                 power[3]);
    }
}

TEST(RendererMappedGeometryGpu, FacetSampling) {
    // Each observed direction is a new query against the two explicit
    // walls. Do not condition the PDF or the energy on successful exits.
    constexpr unsigned count = 65536;
    auto const         samples = test::l3_probe("L3FacetSampling", widths.size() * views.size() * count * 2);
    unsigned           offset = 0;
    for (double r : widths) {
        for (auto v : views) {
            SCOPED_TRACE(std::format("r={} z={}", r, v.z));
            auto const ref = integrate(v, r * r, 256);
            unsigned   left = 0, rejected = 0, below = 0, overlap = 0;
            double     local = 0, escaped = 0, down = 0;
            Direction  moment{};
            for (unsigned j = 0; j < count; ++j) {
                auto const&     ray = samples.at(offset++);
                auto const&     value = samples.at(offset++);
                Direction const l{ray[0], ray[1], ray[2]};
                ASSERT_NEAR(std::hypot(l.x, l.y, l.z), 1., 1e-5);
                ASSERT_TRUE(ray[3] == 0 || ray[3] == 1);
                left += ray[3] == 0;
                auto const   n = across(slope, ray[3] == 0 ? 1 : -1);
                double const nv = cosine(n, v), nl = cosine(n, l);
                ASSERT_GT(nv, 0.);
                if (nl <= 0) {
                    ++rejected;
                    ASSERT_EQ(value, (std::array<float, 4>{}));
                    continue;
                }
                // G2 / G1 is the local white-metal throughput.
                auto const   smith = ggx_control(r * r, nv, nl, std::sqrt((1 + cosine(v, l)) / 2));
                double const weight = nl * smith.brdf / smith.density;
                ASSERT_NEAR(value[3], weight, tolerance(weight)) << j;
                local += value[3];
                if (l.z <= 0) {
                    ++below;
                    down += value[3];
                    ASSERT_EQ(value[0], 0);
                    ASSERT_EQ(value[1], 0);
                    ASSERT_EQ(value[2], 0);
                    continue;
                }
                auto const expected = trace_profile(groove, v, l, r * r);
                ASSERT_GT(value[1], 0.);
                ASSERT_NEAR(value[0], expected.projected, tolerance(expected.projected)) << j;
                ASSERT_NEAR(value[1], expected.density, tolerance(expected.density)) << j;
                double const throughput = expected.projected / expected.density;
                ASSERT_NEAR(value[2], throughput, tolerance(throughput)) << j;
                ASSERT_LE(value[2], 1.001);
                escaped += value[2];
                moment.x += l.x;
                moment.y += l.y;
                moment.z += l.z;
                overlap += cosine(across(n, -1), v) > 0 && cosine(across(n, -1), l) > 0;
            }
            double const mass = 1. - double(rejected + below) / count;
            EXPECT_NEAR(double(left) / count, projected(v) * exposed(v), 1. / count);
            EXPECT_NEAR(mass, ref.accepted, .003);
            EXPECT_NEAR(moment.x / count, ref.mean_x, .003);
            EXPECT_NEAR(moment.y / count, 0., .003);
            EXPECT_NEAR(moment.z / count, ref.mean_z, .003);
            EXPECT_NEAR(local / count, ref.local, .003);
            EXPECT_NEAR(escaped / count, ref.escape, .003);
            EXPECT_NEAR((local - escaped) / count, ref.intercepted, .003);
            EXPECT_NEAR(down / count, ref.downward, .003);
            if (v.z == 1.)
                EXPECT_GT(overlap, 0u);
            std::cout << std::format(
                "Facet trials r={} z={} reject={} below={} overlap={} accepted={}/{} local={} down={} blocked={} escape={}\n", r, v.z,
                rejected, below, overlap, mass, ref.accepted, local / count, down / count, (local - escaped) / count, escaped / count);
        }
    }
}

enum class Shape { Flat, Groove, Mapped };

scene::RenderWorldSnapshot surface(Shape shape, double r) {
    auto  world = test::world();
    auto& sun = world.lights.front();
    sun.entity = 3;
    sun.properties.shadows = true;
    sun.properties.color = {1, 1, 1};
    sun.properties.intensity = 1;
    world.camera.projection_kind = scene::CameraProjection::Orthographic;
    world.camera.far_distance_m = 50;
    for (unsigned i = 0; i < 2; ++i) {
        float const sign = i == 0 ? 1.F : -1.F;
        float const depth = shape == Shape::Groove ? 3.F : 0.F;
        float const x = i == 0 ? -4.F : 0.F;
        auto&       wall = world.sections.emplace_back(test::section(i + 1));
        auto        mesh = std::make_shared<assets::MeshAsset>();
        // Engine world Z increases into the groove.
        for (auto u : {0.F, 1.F}) {
            float const z = i == 0 ? depth * u : depth * (1 - u);
            for (auto y : {-1.F, 1.F}) {
                mesh->vertices.push_back({.position = {x + 4 * u, y, z},
                                          .normal = {sign * depth / 5, 0, depth > 0 ? -.8F : -1.F},
                                          .uv = {u, .5F - .5F * y},
                                          .tangent = {depth > 0 ? .8F : 1.F, 0, sign * depth / 5, 1}});
            }
        }
        mesh->indices = {0, 1, 2, 2, 1, 3};
        mesh->min = {x, -1, 0};
        mesh->max = {x + 4, 1, depth};
        wall.mesh = mesh;
        wall.material.base_color = {1, 1, 1};
        wall.material.roughness = float(r);
        wall.material.metallic = 1;
        wall.material.double_sided = false;
        if (shape == Shape::Mapped) {
            // Exactly representable signed XYZ (+/-3/8,0,1/2) normalizes
            // to the same 3:4 slope without an 8-bit or BC perturbation.
            auto image = std::make_shared<assets::ImageAsset>();
            image->encoded = platform::encode_pfm({.width = 1, .height = 1, .pixels = {.5F + sign * .1875F, .5F, .75F, 1.F}});
            wall.material.normal_texture.image = image;
            wall.material.normal_texture.color_space = assets::TextureColorSpace::Linear;
        }
    }
    return world;
}

constexpr unsigned   width = 512, height = 8;
constexpr std::array shape_names{"flat", "groove", "mapped"};

void compare_opening(renderer::Renderer& viewer, scene::RenderWorldSnapshot const& world, renderer::FrameOptions frame,
                     test::PrimaryCase provider, Shape shape, Pair const& pair, double r, unsigned mode) {
    using namespace renderer;
    auto const& [name, v, l] = pair;
    auto const& camera = world.camera;
    auto const  policy = policies[mode - 1];
    auto const  label = hemisphere_names[static_cast<unsigned>(policy)];
    SCOPED_TRACE(std::format("{} shape={} {} {} r={}", provider.label, shape_names[static_cast<unsigned>(shape)], name, label, r));
    frame.normal_comparison.hemisphere = policy;
    viewer.draw(camera, frame);
    auto const& plan = viewer.frame_plan();
    ASSERT_TRUE(plan.available() && provider.matches(plan));
    ASSERT_EQ(plan.visibility.effective, FrameProvider::RayTracedShadows);
    ASSERT_EQ(plan.effective.normal_comparison.hemisphere, policy);
    auto const     ids = viewer.capture_surface_ids();
    auto const     guides = viewer.capture_linear(Output::Normals);
    auto const     direct = viewer.capture_linear(Output::DirectSpecular);
    unsigned const start = width * (height / 2);
    double         sum = 0, expected = 0, unshadowed = 0, peak = 0, replay = 0;
    unsigned       misses = 0, checked = 0;
    double         worst = 0, worst_relative = 0;
    for (unsigned wall = 0; wall < 2; ++wall) {
        double const sign = wall == 0 ? 1. : -1.;
        auto const   eye = across(v, sign), light = across(l, sign);
        auto const   n = shape == Shape::Mapped ? horizon_frame(slope, eye, mode) : shape == Shape::Flat ? flat : slope;
        double const share = shape == Shape::Groove ? projected(eye) * exposed(eye) : .5;
        double const lit = shape == Shape::Groove ? projected(eye) * std::min(exposed(eye), exposed(light)) : .5;
        double const value = response(n, eye, light, r * r);
        peak = std::max(peak, value);
        expected += lit * value;
        unshadowed += share * value;
        unsigned seen = 0, bright = 0;
        for (unsigned col = 0; col < width; ++col) {
            unsigned const p = start + (wall == 0 ? col : width - 1 - col);
            ASSERT_TRUE(ids.pixels.at(p) == 1 || ids.pixels.at(p) == 2) << col;
            if (ids.pixels[p] != wall + 1) {
                continue;
            }
            ++seen;
            double const pixel = direct.pixels.at(4 * p);
            ASSERT_TRUE(std::isfinite(pixel) && pixel >= 0);
            sum += pixel;
            bright += pixel > 1e-6;
            ASSERT_NEAR(guides.pixels.at(4 * p), sign * n.x, .001) << col;
            ASSERT_NEAR(guides.pixels.at(4 * p + 1), 0, .001) << col;
            ASSERT_NEAR(guides.pixels.at(4 * p + 2), -n.z, .001) << col;
            double const x = (col + .5) / width;
            ASSERT_LE(x, share + 2. / width);
            Direction const stored{sign * guides.pixels.at(4 * p), 0, -guides.pixels.at(4 * p + 2)};
            double const    replay_value =
                frame.software_primary() ? response(stored, eye, light, r * r, std::hypot(stored.x, stored.z)) : value;
            replay += x < lit ? replay_value : 0.;
            if (std::abs(x - lit) > 2. / width) {
                double const predicted = x < lit ? value : 0.;
                double const input = x < lit ? replay_value : 0.;
                ASSERT_NEAR(pixel, input, .005 * input + 1e-6) << col;
                // Keep the ideal end-to-end target visible independently
                // of the diagnostic replay of the packed lighting input.
                ++checked;
                double const error = std::abs(pixel - predicted);
                if (error > .005 * predicted + 1e-6) {
                    ++misses;
                    if (predicted > 0) {
                        worst_relative = std::max(worst_relative, error / predicted);
                    }
                }
                worst = std::max(worst, error);
            }
        }
        ASSERT_NEAR(double(seen) / width, share, 2. / width);
        ASSERT_NEAR(double(bright) / width, value > 1e-6 ? lit : 0., 2. / width);
    }
    sum /= width;
    replay /= width;
    ASSERT_NEAR(sum, replay, .005 * replay + 1e-6 + 4 * peak / width);
    if (shape == Shape::Groove) {
        EXPECT_NEAR(expected, opening(v, l, r * r), 1e-9);
        if (v.x == 0 && l.x == grazing.x && mode == 1) {
            frame.technique = Technique::Off;
            viewer.draw(camera, frame);
            auto const control = viewer.capture_linear(Output::DirectSpecular);
            double     average = 0;
            for (unsigned col = 0; col < width; ++col) {
                average += control.pixels.at(4 * (start + col)) / width;
            }
            EXPECT_NEAR(average, unshadowed, .005 * unshadowed + 1e-6);
            EXPECT_GT(average, 1.5 * sum);
        }
    }
    std::cout << std::format(
        "Opening {} shape={} {} {} r={} direct={} reference={} replay={} ideal_misses={} checked={} worst={} relative_miss={}\n",
        provider.label, shape_names[static_cast<unsigned>(shape)], name, label, r, sum, expected, replay, misses, checked, worst,
        worst_relative);
}

TEST(RendererMappedGeometryGpu, ProjectedFootprint) {
    using namespace renderer;
    graphics::Device device(test::validation());
    Renderer         viewer(device, test::shader_assets());
    viewer.resize(width, height);
    FrameOptions frame{.technique = Technique::RayTraced, .ambient_occlusion = false};
    frame.environment_lighting = frame.visible_background = frame.surface_emission = false;
    frame.transmission = frame.participating_media = false;
    frame.specular_indirect = scene::SpecularIndirect::Off;
    frame.diffuse_indirect = scene::DiffuseIndirect::Off;
    frame.capture_guides = true;
    select_frame_output(frame, Output::DirectSpecular);

    for (auto shape : {Shape::Flat, Shape::Groove, Shape::Mapped}) {
        for (double r : widths) {
            auto world = surface(shape, r);
            for (auto const& pair : pairs) {
                auto const& [name, v, l] = pair;
                auto& camera = world.camera;
                camera.position = {float(12 * v.x), 0, float(-12 * v.z)};
                camera.yaw = float(-std::atan2(v.x, v.z));
                camera.orthographic_width_m = float(8 * v.z);
                camera.orthographic_height_m = camera.orthographic_width_m * height / width;
                world.lights.front().properties.direction = {float(l.x), 0, float(-l.z)};
                test::publish(viewer, world, true);

                for (auto const& provider : test::primary_cases) {
                    provider.apply(frame);
                    for (unsigned mode = 1; mode <= policies.size(); ++mode) {
                        ASSERT_NO_FATAL_FAILURE(compare_opening(viewer, world, frame, provider, shape, pair, r, mode));
                    }
                }
            }
        }
    }
}
} // namespace
