#include "tools/capture/experiment_storage.h"

#include "engine/platform/diagnostics/artifact_identity.h"
#include "engine/platform/hdr_image.h"
#include "engine/platform/png.h"

#include <cmath>
#include <fstream>

namespace tajs::capture::storage {
namespace {
namespace fs = std::filesystem;
using renderer::Output;

struct Quantity {
    unsigned         channels;
    std::string_view units;
    bool             discrete = false;
};

Quantity quantity(std::string_view name) {
    if (name == output_key(Output::SurfaceId)) {
        return {1, "Entity ID", true};
    }
    if (name == output_key(Output::TriangleIdentity)) {
        return {3, "Row and triangle", true};
    }
    if (name == output_key(Output::LinearDepth)) {
        return {1, "m"};
    }
    if (name == output_key(Output::Uv0)) {
        return {2, "UV"};
    }
    if (name == output_key(Output::Normals)) {
        return {3, "World XYZ"};
    }
    if (name == output_key(Output::ShadowVisibility)) {
        return {3, "Visibility"};
    }
    if (name == output_key(Output::BaseColor)) {
        return {3, "Linear reflectance"};
    }
    return {3, "Scene-linear RGB"};
}

using Id = scene::EntityId;

struct Samples {
    std::vector<Id>   ids;
    core::LinearImage linear;
    Json value(std::size_t pixel, unsigned channels) const {
        if (!ids.empty()) {
            // A JavaScript number cannot represent every native entity identity.
            return std::to_string(ids[pixel]);
        }
        auto values = Json::array();
        for (unsigned c = 0; c < channels; ++c) {
            values.push_back(linear.pixels[pixel * 4 + c]);
        }
        return values;
    }
};

Samples read_samples(fs::path const& directory, Json& entry, unsigned width, unsigned height, bool discrete) {
    auto const path = directory / entry.at("raw").get<std::string>();
    auto const length = fs::file_size(path);
    auto const pixels = static_cast<std::size_t>(width) * height;
    entry["sha256"] = platform::diagnostics::file_sha256(path);
    std::ifstream input(path, std::ios::binary);
    input.exceptions(std::ios::badbit | std::ios::failbit);
    Samples samples;
    if (discrete) {
        if (length != pixels * sizeof(Id)) {
            throw std::runtime_error("Mismatched surface identity extent.");
        }
        samples.ids.resize(pixels);
        input.read(reinterpret_cast<char*>(samples.ids.data()), static_cast<std::streamsize>(length));
    } else {
        std::vector<std::uint8_t> bytes(length);
        input.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(length));
        samples.linear = platform::decode_hdr_image(bytes, false);
        if (samples.linear.width != width || samples.linear.height != height) {
            throw std::runtime_error("Mismatched numeric capture extent.");
        }
    }
    return samples;
}

double delta_at(Samples const& a, Samples const& b, std::size_t pixel, Quantity signal) {
    if (!a.ids.empty()) {
        return a.ids[pixel] == b.ids[pixel] ? 0. : 1.;
    }
    double magnitude = 0;
    for (unsigned c = 0; c < signal.channels; ++c) {
        auto const   index = pixel * 4 + c;
        double const delta = std::abs(static_cast<double>(a.linear.pixels[index]) - b.linear.pixels[index]);
        if (!std::isfinite(delta)) {
            throw std::runtime_error("Nonfinite numeric samples cannot be compared.");
        }
        magnitude = std::max(magnitude, delta);
    }
    // Both halves of a triangle index carry identity, never distance.
    return signal.discrete && magnitude > 0 ? 1. : magnitude;
}

Json differences(fs::path const& directory, std::string const& name, unsigned width, unsigned height, std::array<Samples, 2> const& pair,
                 std::array<Samples, 2> const& surfaces) {
    bool const  entities = !pair[0].ids.empty();
    bool const  all = entities || name == output_key(Output::Lighting);
    auto const  signal = quantity(name);
    auto const  pixels = static_cast<std::size_t>(width) * height;
    std::size_t count = 0, changed = 0, worst = 0, coverage = 0, other = 0;
    double      peak = 0, sum = 0;
    auto const  included = [&](std::size_t i) { return all || (surfaces[0].ids[i] != 0 && surfaces[0].ids[i] == surfaces[1].ids[i]); };
    for (std::size_t i = 0; i < pixels; ++i) {
        if (!included(i)) {
            continue;
        }
        double const delta = delta_at(pair[0], pair[1], i, signal);
        if (!count || delta > peak) {
            worst = i;
            peak = delta;
        }
        ++count;
        sum += delta * delta;
        if (delta > 0) {
            ++changed;
            if (entities) {
                if (!pair[0].ids[i] || !pair[1].ids[i]) {
                    ++coverage;
                } else {
                    ++other;
                }
            } else if (signal.discrete && pair[0].linear.pixels[4 * i] != pair[1].linear.pixels[4 * i]) {
                ++other;
            }
        }
    }
    Json result = {{"status", count ? "compared" : "no_common_hits"},
                   {"units", signal.units},
                   {"channels", signal.channels},
                   {"scope", all ? "All pixels" : "Matching foreground entities"},
                   {"samples", count},
                   {"changed", changed}};
    if (!count) {
        return result;
    }
    if (entities) {
        result["coverage_changes"] = coverage;
        result["different_entities"] = other;
    } else if (signal.discrete) {
        result["different_rows"] = other;
        result["different_triangles"] = changed - other;
    } else {
        result["peak"] = peak;
        result["rms"] = std::sqrt(sum / static_cast<double>(count));
    }
    result["probe"] = {{"x", worst % width},
                       {"y", worst / width},
                       {"A", pair[0].value(worst, signal.channels)},
                       {"B", pair[1].value(worst, signal.channels)}};
    std::vector<std::uint8_t> image(pixels * 4, 255);
    for (std::size_t i = 0; i < pixels; ++i) {
        auto const offset = i * 4;
        if (!included(i)) {
            image[offset] = 39;
            image[offset + 1] = 44;
            image[offset + 2] = 55;
            continue;
        }
        auto const delta = delta_at(pair[0], pair[1], i, signal);
        auto const t = peak > 0 ? std::sqrt(delta / peak) : 0.;
        image[offset] = static_cast<std::uint8_t>(255 * std::min(t * 1.6, 1.));
        image[offset + 1] = static_cast<std::uint8_t>(218 * t * t);
        image[offset + 2] = static_cast<std::uint8_t>(255 * t * (1. - t) + 69 * t);
    }
    auto const file = "difference-" + name + ".png";
    platform::write_png(directory / file, width, height, std::move(image));
    result["heatmap"] = file;
    return result;
}
} // namespace

void compare_observations(std::filesystem::path const& directory, Json& run) {
    auto const             width = run.at("width").get<unsigned>();
    auto const             height = run.at("height").get<unsigned>();
    auto&                  results = run["comparisons"];
    auto&                  a = run.at("variants").at("A").at("observations");
    auto&                  b = run.at("variants").at("B").at("observations");
    std::array<Samples, 2> surfaces;
    auto const             identity = output_key(Output::SurfaceId);
    auto const             measure = [&](std::string const& key) {
        auto& left = a.at(key);
        auto& right = b.at(key);
        if (!left.at("available").get<bool>() || !right.at("available").get<bool>()) {
            results[key] = {{"status", "unavailable"}};
            return;
        }
        if (left.at("providers").at("output").value("excluded_surfaces", "") !=
            right.at("providers").at("output").value("excluded_surfaces", "")) {
            results[key] = {{"status", "incompatible_surfaces"}};
            return;
        }
        bool const ids = key == identity;
        if (!ids && key != output_key(Output::Lighting) && surfaces[0].ids.empty()) {
            results[key] = {{"status", "no_surface_identity"}};
            return;
        }
        std::array pair{read_samples(directory, left, width, height, ids), read_samples(directory, right, width, height, ids)};
        results[key] = differences(directory, key, width, height, pair, surfaces);
        if (ids) {
            surfaces = std::move(pair);
        }
    };
    measure(identity);
    for (auto const& [name, observation] : a.items()) {
        if (name != identity) {
            measure(name);
        }
    }
}
} // namespace tajs::capture::storage
