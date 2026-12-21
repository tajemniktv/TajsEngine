#include "engine/core/diagnostics/diagnostics.h"
#include "engine/assets/pbrt.h"
#include "engine/assets/density_grid.h"
#include "engine/assets/absorption_spectrum.h"
#include "engine/assets/pbrt_spectrum.h"
#include "engine/assets/ply.h"
#include "engine/platform/hdr_image.h"
#include "engine/platform/image.h"
#include "engine/platform/pfm_image.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <fstream>
#include <functional>
#include <limits>
#include <map>
#include <numbers>
#include <set>
#include <sstream>
#include <string_view>
#include <utility>

namespace tajs::assets {
namespace {
using Path = std::filesystem::path;
using Point = DirectX::XMFLOAT3;
using Matrix = DirectX::XMFLOAT4X4;
constexpr float       pi = std::numbers::pi_v<float>;
constexpr std::size_t maximum_payload = 1ULL << 30;
constexpr std::size_t maximum_vertices = maximum_payload / sizeof(MeshVertex);
constexpr std::size_t maximum_curve_batch_vertices = 1U << 20;
constexpr std::size_t curves_per_batch = 2048;

std::string path_text(Path const& path) {
    auto const value = path.generic_u8string();
    return {reinterpret_cast<char const*>(value.data()), value.size()};
}

Matrix identity() { return {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1}; }
Matrix multiply(Matrix const& a, Matrix const& b) {
    Matrix result{};
    for (unsigned i = 0; i < 4; ++i)
        for (unsigned j = 0; j < 4; ++j) {
            double value = 0;
            for (unsigned k = 0; k < 4; ++k)
                value += double(a.m[i][k]) * b.m[k][j];
            if (!std::isfinite(value) || std::abs(value) > std::numeric_limits<float>::max()) {
                throw std::invalid_argument("PBRT: transform overflow.");
            }
            result.m[i][j] = static_cast<float>(value);
        }
    return result;
}
Matrix inverse(Matrix const& matrix) {
    double m[4][8]{};
    for (unsigned i = 0; i < 4; ++i)
        for (unsigned j = 0; j < 4; ++j) {
            m[i][j] = matrix.m[i][j];
            m[i][j + 4] = i == j ? 1 : 0;
        }
    for (unsigned i = 0; i < 4; ++i) {
        unsigned pivot = i;
        for (unsigned j = i + 1; j < 4; ++j)
            if (std::abs(m[j][i]) > std::abs(m[pivot][i]))
                pivot = j;
        if (m[pivot][i] == 0)
            throw std::invalid_argument("PBRT: singular transform.");
        if (pivot != i)
            for (unsigned j = 0; j < 8; ++j)
                std::swap(m[i][j], m[pivot][j]);
        double const scale = m[i][i];
        for (auto& value : m[i])
            value /= scale;
        for (unsigned row = 0; row < 4; ++row)
            if (row != i) {
                double const factor = m[row][i];
                for (unsigned j = 0; j < 8; ++j)
                    m[row][j] -= factor * m[i][j];
            }
    }
    Matrix result{};
    for (unsigned i = 0; i < 4; ++i)
        for (unsigned j = 0; j < 4; ++j) {
            if (!std::isfinite(m[i][j + 4]) || std::abs(m[i][j + 4]) > std::numeric_limits<float>::max()) {
                throw std::invalid_argument("PBRT: unrepresentable inverse transform.");
            }
            result.m[i][j] = static_cast<float>(m[i][j + 4]);
        }
    return result;
}
Point add(Point a, Point b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
Point subtract(Point a, Point b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
Point scale(Point a, float s) { return {a.x * s, a.y * s, a.z * s}; }
float dot(Point a, Point b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
Point cross(Point a, Point b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
Point normalized(Point v) {
    auto const extent = std::max({std::abs(v.x), std::abs(v.y), std::abs(v.z)});
    if (!(extent > 0) || !std::isfinite(extent))
        throw std::invalid_argument("PBRT: zero or invalid normal/direction.");
    v = scale(v, 1 / extent);
    return scale(v, 1 / std::sqrt(dot(v, v)));
}
Matrix frame(Point position, Point forward, Point up = {0, 1, 0}) {
    auto const z = normalized(forward);
    if (std::abs(dot(z, normalized(up))) > .9999F)
        up = {1, 0, 0};
    auto const x = normalized(cross(up, z)), y = cross(z, x);
    return {x.x, x.y, x.z, 0, y.x, y.y, y.z, 0, z.x, z.y, z.z, 0, position.x, position.y, position.z, 1};
}

struct Token {
    std::string text;
    std::size_t line = 1;
    bool        quoted = false;
};
class Lexer {
public:
    Lexer(std::span<std::uint8_t const> bytes, Path path)
        : text_(reinterpret_cast<char const*>(bytes.data()), bytes.size()), path_(std::move(path)) {
        if (text_.starts_with("\xef\xbb\xbf"))
            offset_ = 3;
        next();
    }
    Token const& peek() const { return token_; }
    bool done() const { return ended_; }
    Token take() {
        auto result = token_;
        if (ended_)
            fail("unexpected end of file");
        next();
        return result;
    }
    [[noreturn]] void fail(std::string const& message) const {
        throw std::invalid_argument("PBRT " + path_text(path_) + ":" + std::to_string(token_.line) + ": " + message + ".");
    }

private:
    void next() {
        for (;;) {
            while (offset_ < text_.size() &&
                   (text_[offset_] == ' ' || text_[offset_] == '\t' || text_[offset_] == '\r' || text_[offset_] == '\n')) {
                if (text_[offset_++] == '\n')
                    ++line_;
            }
            if (offset_ == text_.size()) {
                token_ = {{}, line_, false};
                ended_ = true;
                return;
            }
            if (text_[offset_] != '#')
                break;
            while (offset_ < text_.size() && text_[offset_] != '\n')
                ++offset_;
        }
        token_ = {{}, line_, false};
        char const first = text_[offset_++];
        if (first == '"') {
            token_.quoted = true;
            bool closed = false;
            while (offset_ < text_.size()) {
                char c = text_[offset_++];
                if (c == '"') {
                    closed = true;
                    break;
                }
                if (c == '\n' || c == '\0')
                    fail("newline or NUL in a quoted string");
                if (c == '\\') {
                    if (offset_ == text_.size())
                        fail("incomplete quoted escape");
                    c = text_[offset_++];
                    if (c == 'n')
                        c = '\n';
                    else if (c == 'r')
                        c = '\r';
                    else if (c == 't')
                        c = '\t';
                    else if (c != '\\' && c != '"')
                        fail("unsupported quoted escape");
                }
                token_.text += c;
            }
            if (!closed)
                fail("unterminated string");
        } else if (first == '[' || first == ']') {
            token_.text = first;
        } else {
            token_.text = first;
            while (offset_ < text_.size()) {
                char const c = text_[offset_];
                if (c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '#' || c == '[' || c == ']' || c == '"')
                    break;
                if (c == '\0')
                    fail("NUL in scene text");
                token_.text += c;
                ++offset_;
            }
        }
        if (token_.text.size() > 1'048'576)
            fail("excessive token size");
    }
    std::string_view text_;
    Path             path_;
    std::size_t      offset_ = 0, line_ = 1;
    bool             ended_ = false;
    Token            token_;
};

float number(Token const& token) {
    float            value = 0;
    std::string_view text = token.text;
    if (text.starts_with('+'))
        text.remove_prefix(1);
    auto const parsed = std::from_chars(text.data(), text.data() + text.size(), value);
    if (token.quoted || parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size() || !std::isfinite(value)) {
        throw std::invalid_argument("PBRT: invalid finite number '" + token.text + "'.");
    }
    return value;
}

struct Parameter {
    std::string        type;
    std::vector<Token> values;
};
using Parameters = std::map<std::string, Parameter>;
std::string string(Lexer& lexer, bool const allow_empty = false) {
    auto token = lexer.take();
    if (!token.quoted || (!allow_empty && token.text.empty()))
        lexer.fail(allow_empty ? "expected a quoted medium name" : "expected a nonempty quoted name");
    return std::move(token.text);
}
Parameters parameters(Lexer& lexer) {
    Parameters result;
    while (!lexer.done() && lexer.peek().quoted) {
        auto const descriptor = lexer.take().text;
        auto const split = descriptor.find_first_of(" \t");
        if (split == std::string::npos)
            lexer.fail("parameter declaration needs a type and name");
        auto const name_start = descriptor.find_first_not_of(" \t", split);
        if (name_start == std::string::npos)
            lexer.fail("empty parameter name");
        auto name = descriptor.substr(name_start);
        if (name.find_first_of(" \t\r\n") != std::string::npos)
            lexer.fail("invalid parameter name");
        Parameter p{descriptor.substr(0, split), {}};
        if (!lexer.peek().quoted && lexer.peek().text == "[") {
            lexer.take();
            while (!lexer.done() && (lexer.peek().quoted || lexer.peek().text != "]")) {
                if (!lexer.peek().quoted && lexer.peek().text == "[")
                    lexer.fail("nested parameter arrays are invalid");
                p.values.push_back(lexer.take());
                if (p.values.size() > maximum_vertices * 3)
                    lexer.fail("excessive parameter array");
            }
            if (lexer.done())
                lexer.fail("unterminated parameter array");
            lexer.take();
        } else {
            p.values.push_back(lexer.take());
        }
        if (p.values.empty())
            lexer.fail("empty parameter array");
        if (!result.emplace(std::move(name), std::move(p)).second)
            lexer.fail("duplicate parameter name");
    }
    return result;
}
Parameter const* find(Parameters const& p, std::string const& name) {
    auto const entry = p.find(name);
    return entry == p.end() ? nullptr : &entry->second;
}
float scalar(Parameters const& p, std::string const& name, float fallback) {
    auto const* entry = find(p, name);
    if (!entry)
        return fallback;
    if ((entry->type != "float" && entry->type != "integer") || entry->values.size() != 1) {
        throw std::invalid_argument("PBRT: '" + name + "' requires one numeric value.");
    }
    return number(entry->values[0]);
}
std::string string(Parameters const& p, std::string const& name, std::string fallback = {}) {
    auto const* entry = find(p, name);
    if (!entry)
        return fallback;
    if ((entry->type != "string" && entry->type != "texture") || entry->values.size() != 1 || !entry->values[0].quoted) {
        throw std::invalid_argument("PBRT: '" + name + "' requires one string value.");
    }
    return entry->values[0].text;
}
bool boolean(Parameters const& p, std::string const& name, bool fallback) {
    auto const* entry = find(p, name);
    if (!entry)
        return fallback;
    if (entry->type != "bool" || entry->values.size() != 1 || (entry->values[0].text != "true" && entry->values[0].text != "false")) {
        throw std::invalid_argument("PBRT: '" + name + "' requires true or false.");
    }
    return entry->values[0].text == "true";
}
Point point(Parameters const& p, std::string const& name, Point fallback) {
    auto const* entry = find(p, name);
    if (!entry)
        return fallback;
    if (entry->values.size() != 3)
        throw std::invalid_argument("PBRT: '" + name + "' requires three numbers.");
    return {number(entry->values[0]), number(entry->values[1]), number(entry->values[2])};
}
float bounded(float value, float low, float high, std::string_view name) {
    if (!(value >= low && value <= high))
        throw std::invalid_argument("PBRT: " + std::string(name) + " is outside its supported range.");
    return value;
}

struct Mapping {
    float u = 1, v = 1, du = 0, dv = 0;
    bool operator==(Mapping const&) const = default;
};
struct Texture {
    Point          factor{1, 1, 1};
    TextureBinding binding{};
    Mapping        mapping{};
    bool           scalar = false;
    bool           missing = false;
};
struct Material {
    std::string              name, key;
    SurfaceMaterial          surface;
    std::optional<Mapping>   mapping;
    std::vector<std::string> missing_bindings{};
};
struct Medium {
    std::string                               key;
    Point                                     absorption{}, scattering{};
    float                                     anisotropy = 0;
    std::shared_ptr<DensityGrid const>        density{};
    std::shared_ptr<AbsorptionSpectrum const> optical_curve{};
    Matrix                                    world_to_unit = identity();
};
struct State {
    Matrix                          transform = identity();
    std::shared_ptr<Material const> material;
    Point                           emission{};
    TextureBinding                  emission_texture;
    bool                            missing_emission = false;
    bool                            emitter = false, two_sided = false, reversed = false;
    std::string                     inside_medium, outside_medium;
};
struct Shape {
    std::size_t mesh;
    Matrix      transform;
    std::string name;
};

struct CurveSample {
    Point position, tangent;
    float u;
};

struct CurveProfile {
    float    width0, width1;
    unsigned sides;
};

struct CurveBatch {
    std::shared_ptr<MeshAsset> mesh;
    std::size_t                count = 1;
};

class Reader {
public:
    Reader(Path path, ModelSourceFile const& observer, ModelImportOptions options) : path_(std::move(path)), observer_(observer) {
        result_.format = ModelFormat::Pbrt;
        result_.import_options = options;
        auto initial = std::make_shared<Material>();
        initial->name = "Default diffuse";
        initial->key = "default";
        initial->surface.specular_factor = 0;
        initial->surface.roughness = 1;
        state_.material = std::move(initial);
    }
    ModelSource read(bool include_unused_images);

private:
    void diagnostic(std::string message) {
        if (messages_.insert(message).second)
            result_.diagnostics.push_back(std::move(message));
    }
    platform::MappedFile bytes(Path const& relative, bool image = false) {
        auto const actual = path_.parent_path() / relative;
        if (image && !std::filesystem::is_regular_file(actual)) {
            throw MissingTextureDependency("PBRT image dependency is missing: " + path_text(relative));
        }
        platform::MappedFile const data(actual);
        if (observed_.insert(relative).second) {
            if (observer_)
                observer_(relative, data.bytes());
        }
        return data;
    }
    Path relative(std::string value) {
        if (value.find('\0') != std::string::npos)
            throw std::invalid_argument("PBRT dependency contains a NUL byte.");
        std::replace(value.begin(), value.end(), '\\', '/');
        Path candidate(std::u8string(value.begin(), value.end()));
        candidate = candidate.lexically_normal();
        if (candidate.is_absolute())
            candidate = candidate.lexically_relative(path_.parent_path());
        if (candidate.empty() || candidate.has_root_path())
            throw std::invalid_argument("PBRT dependency is on a different volume.");
        return candidate;
    }
    pbrt_spectrum::Distribution spectrum(Parameter const& parameter, std::string const& name);
    Point spectral_rgb(std::array<float, 3> rgb, pbrt_spectrum::Use use);
    Point color(Parameters const& p, std::string const& name, Point fallback, pbrt_spectrum::Use use = pbrt_spectrum::Use::Reflectance);
    float index_of_refraction(Parameters const& p, std::string const& name, float fallback, bool relative = false);
    void define_medium(std::string const& name, std::string const& key, Parameters const& p);
    Medium medium(std::string const& name) const;
    Point conductor_reflectance(Parameters const& p, std::string const& prefix);
    void hair_material(SurfaceMaterial& surface, Parameters const& p);
    Texture texture(Parameters const& p, std::string const& name, Point fallback, bool scalar = false);
    Texture image_texture(Path const& path, bool linear, Mapping mapping = {});
    Texture bake_texture(std::string const& name, std::string const& key, std::span<Texture const> inputs,
                         std::function<Point(std::span<Point const>)> const& evaluate, bool scalar = false, bool normalize = false,
                         std::function<float(std::span<Point const>)> const& coverage = {});
    void define_texture(std::string const& name, std::string const& category, std::string const& type, Parameters const& p);
    std::shared_ptr<Material const> material(std::string const& name, std::string const& key, std::string const& type, Parameters const& p);
    void parse(Path const& file);
    void camera(std::string const& type, Parameters const& p);
    void light(std::string const& type, Parameters const& p);
    void shape(std::string const& type, Parameters const& p, std::string const& key);
    MeshAsset mesh(std::string const& type, Parameters const& p);
    CurveProfile sample_curve(Parameters const& p);
    void append_curve(MeshAsset& mesh, CurveProfile const& profile);
    void finish_curve_batch();
    void finish_mesh(MeshAsset& mesh, std::optional<Mapping> const& mapping, bool reversed);
    void instance(Shape shape);

    Path                                                               path_;
    ModelSourceFile const&                                             observer_;
    GeometryStaging                                                    staging_;
    ModelSource                                                        result_;
    State                                                              state_;
    std::vector<State>                                                 states_;
    std::vector<char>                                                  scopes_;
    std::map<std::string, Matrix>                                      coordinates_;
    std::map<std::pair<std::string, bool>, Texture>                    textures_;
    std::map<std::string, std::shared_ptr<Material const>>             materials_;
    std::map<std::string, Medium>                                      media_;
    std::map<std::string, std::vector<Shape>>                          objects_;
    std::map<std::pair<Path, bool>, std::shared_ptr<ImageAsset const>> images_;
    std::map<std::string, pbrt_spectrum::Distribution>                 spectra_;
    std::set<Path>                                                     observed_, active_files_;
    std::set<std::string>                                              messages_;
    std::optional<std::string>                                         object_;
    std::map<Path, std::size_t>                                        curve_file_occurrences_;
    std::optional<CurveBatch>                                          curve_batch_;
    std::vector<Point>                                                 curve_controls_;
    std::vector<CurveSample>                                           curve_samples_;
    std::size_t                                                        curve_bytes_ = 0, curve_count_ = 0, curve_mesh_count_ = 0;
    std::size_t                                                        curve_loose_spans_ = 0, curve_capped_spans_ = 0;
    double                                                             curve_max_width_ratio_ = 0;
    std::size_t                                                        baked_pixels_ = 0;
    unsigned                                                           film_width_ = 1280, film_height_ = 720;
    bool                                                               world_ = false;
};

pbrt_spectrum::Distribution Reader::spectrum(Parameter const& parameter, std::string const& name) {
    auto const& values = parameter.values;
    if (parameter.type == "blackbody") {
        if (values.size() != 1)
            throw std::invalid_argument("PBRT-v4 blackbody '" + name + "' requires one temperature; set light scale separately.");
        return pbrt_spectrum::blackbody(number(values.front()));
    }
    if (parameter.type != "spectrum" && parameter.type != "float") {
        throw std::invalid_argument("PBRT: '" + name + "' requires a spectrum or a constant scalar.");
    }
    if (values.size() == 1 && !values.front().quoted) {
        return pbrt_spectrum::constant(number(values.front()));
    }
    if (parameter.type == "float")
        throw std::invalid_argument("PBRT: scalar spectrum '" + name + "' needs one value.");
    std::vector<pbrt_spectrum::Sample> samples;
    auto const                         append = [&](Token const& wavelength, Token const& value) {
        if (samples.size() >= 65'536)
            throw std::invalid_argument("PBRT spectrum exceeds 65536 wavelength samples.");
        samples.push_back({number(wavelength), number(value)});
    };
    if (values.front().quoted) {
        if (values.size() != 1)
            throw std::invalid_argument("PBRT: spectrum '" + name + "' requires one named distribution or file.");
        auto const& source = values.front().text;
        if (auto const found = spectra_.find(source); found != spectra_.end())
            return found->second;
        if (auto named = pbrt_spectrum::named(source)) {
            diagnostic(
                "PBRT named spectral data are integrated from the pinned upstream tables; native materials and lights retain RGB approximations.");
            return spectra_.emplace(source, std::move(*named)).first->second;
        }
        auto const file = relative(source);
        if (!std::filesystem::is_regular_file(path_.parent_path() / file)) {
            throw std::invalid_argument("PBRT: unknown named spectrum or missing spectral file '" + source + "'.");
        }
        auto const data = bytes(file);
        Lexer      lexer(data.bytes(), file);
        while (!lexer.done()) {
            auto const wavelength = lexer.take();
            if (lexer.done())
                lexer.fail("spectral file needs wavelength/value pairs");
            append(wavelength, lexer.take());
        }
        auto result = pbrt_spectrum::sampled(samples);
        spectra_.emplace(source, result);
        return result;
    }
    if (values.size() % 2 != 0)
        throw std::invalid_argument("PBRT: sampled spectrum '" + name + "' needs wavelength/value pairs.");
    for (std::size_t i = 0; i < values.size(); i += 2)
        append(values[i], values[i + 1]);
    return pbrt_spectrum::sampled(samples);
}

Point Reader::spectral_rgb(std::array<float, 3> rgb, pbrt_spectrum::Use use) {
    bool clipped = false;
    for (auto& value : rgb) {
        float const maximum = use == pbrt_spectrum::Use::Reflectance ? 1.F : std::numeric_limits<float>::max();
        if (value < -.00001F || value > maximum + .00001F)
            clipped = true;
        value = std::clamp(value, 0.F, maximum);
    }
    if (clipped)
        diagnostic(
            "PBRT spectral colors outside the native linear-sRGB gamut are clipped; the managed source retains the original spectrum.");
    return {rgb[0], rgb[1], rgb[2]};
}

Point Reader::color(Parameters const& p, std::string const& name, Point fallback, pbrt_spectrum::Use use) {
    auto const* entry = find(p, name);
    if (!entry)
        return fallback;
    Point result{};
    if (entry->type == "rgb" || entry->type == "color") {
        result = point(p, name, fallback);
    } else if (entry->type == "float" && entry->values.size() == 1 && !entry->values[0].quoted) {
        float const value = number(entry->values[0]);
        result = {value, value, value};
    } else if (entry->type == "spectrum" || entry->type == "blackbody") {
        auto const distribution = spectrum(*entry, name);
        result = spectral_rgb(pbrt_spectrum::to_rgb(distribution, use), use);
        diagnostic(
            "PBRT spectra use 1 nm CIE 1931 integration over 360-830 nm: D65-weighted reflectance and direct emitted radiance. Spectral transport and metamerism are reduced to linear sRGB.");
    } else {
        throw std::invalid_argument("PBRT: '" + name + "' requires RGB, scalar, sampled, named, file or blackbody spectral values.");
    }
    if (std::min({result.x, result.y, result.z}) < 0)
        throw std::invalid_argument("PBRT: negative RGB radiance/reflectance.");
    return result;
}

float Reader::index_of_refraction(Parameters const& p, std::string const& name, float fallback, bool relative) {
    auto const* entry = find(p, name);
    if (!entry)
        return fallback;
    auto const validate = [relative](float value) {
        if (relative) {
            if (!(value > 0) || !std::isfinite(value))
                throw std::invalid_argument("PBRT dielectric relative IOR must be finite and positive.");
            return value;
        }
        return bounded(value, 1, 3, "dielectric IOR");
    };
    if (entry->type == "float" || entry->type == "integer")
        return validate(scalar(p, name, fallback));
    auto const distribution = spectrum(*entry, name);
    auto const value = pbrt_spectrum::photopic_mean(distribution);
    diagnostic(
        "PBRT wavelength-dependent dielectric IOR is reduced to a D65/photopic mean; the native material does not retain dispersion.");
    return validate(static_cast<float>(value));
}

Medium Reader::medium(std::string const& name) const {
    if (name.empty())
        return {};
    auto const found = media_.find(name);
    if (found == media_.end())
        throw std::invalid_argument("PBRT: undefined medium '" + name + "'. Declare the named medium before its camera or shape.");
    return found->second;
}

void Reader::define_medium(std::string const& name, std::string const& key, Parameters const& p) {
    if (name.empty())
        throw std::invalid_argument("PBRT: the empty medium name denotes vacuum and cannot be redefined.");
    auto const type = string(p, "type");
    if (type != "homogeneous" && type != "uniformgrid")
        throw std::invalid_argument("PBRT: medium '" + type + "' is unsupported. Use homogeneous media or a scalar uniformgrid.");
    if (!string(p, "preset").empty())
        throw std::invalid_argument("PBRT: measured medium presets require explicit sigma_a and sigma_s coefficients before import.");
    auto const  emission = color(p, "Le", {}, pbrt_spectrum::Use::Radiance);
    float const emission_scale = bounded(scalar(p, "Lescale", 1), 0, std::numeric_limits<float>::max(), "medium emission scale");
    if (emission_scale > 0 && std::max({emission.x, emission.y, emission.z}) > 0)
        throw std::invalid_argument(
            "PBRT: emissive media require volume emission integration. Absorption and scattering media are supported.");
    float const factor = bounded(scalar(p, "scale", 1), 0, std::numeric_limits<float>::max(), "medium scale");
    Medium      result{.key = key,
                       .absorption = scale(color(p, "sigma_a", {1, 1, 1}, pbrt_spectrum::Use::Coefficient), factor),
                       .scattering = scale(color(p, "sigma_s", {1, 1, 1}, pbrt_spectrum::Use::Coefficient), factor),
                       .anisotropy = scalar(p, "g", 0)};
    if (auto const* entry = find(p, "sigma_a");
        entry && entry->type == "spectrum" && result.scattering.x == 0.F && result.scattering.y == 0.F && result.scattering.z == 0.F) {
        result.optical_curve = std::make_shared<AbsorptionSpectrum const>(spectrum(*entry, "sigma_a"), factor);
        result.absorption = result.optical_curve->rgb();
        diagnostic("PBRT retained the non-scattering absorption spectrum. Enable Spectral absorption for bounded boundary segments.");
    }
    auto const extinction = add(result.absorption, result.scattering);
    if (!(std::abs(result.anisotropy) < 1) || !std::isfinite(extinction.x) || !std::isfinite(extinction.y) || !std::isfinite(extinction.z))
        throw std::invalid_argument("PBRT media require finite extinction and anisotropy strictly between -1 and 1.");
    if (type == "uniformgrid") {
        auto const* density = find(p, "density");
        if (!density || density->type != "float" || find(p, "temperature") || find(p, "LeScale")) {
            throw std::invalid_argument("PBRT: a spatial density-field requires non-emissive scalar float density samples.");
        }
        auto const dimension = [&](std::string const& axis) {
            float const size = bounded(scalar(p, axis, 0), 1, DensityGrid::max_axis, axis);
            if (size != std::floor(size)) {
                throw std::invalid_argument("PBRT: density dimensions must be whole numbers.");
            }
            return static_cast<unsigned>(size);
        };
        DensityGrid::Extent const extent{dimension("nx"), dimension("ny"), dimension("nz")};
        if (density->values.size() != extent[0] * extent[1] * extent[2]) {
            throw std::invalid_argument("PBRT: density sample count does not match nx × ny × nz.");
        }
        std::vector<float> samples;
        samples.reserve(density->values.size());
        for (auto const& token : density->values) {
            samples.push_back(number(token));
        }
        result.density = std::make_shared<DensityGrid const>(extent, std::move(samples));
        auto const p0 = point(p, "p0", {});
        auto const size = subtract(point(p, "p1", {1, 1, 1}), p0);
        if (!(size.x > 0 && size.y > 0 && size.z > 0)) {
            throw std::invalid_argument("PBRT: medium p1 must be greater than p0 on each axis.");
        }
        Matrix const unit_to_local{size.x, 0, 0, 0, 0, size.y, 0, 0, 0, 0, size.z, 0, p0.x, p0.y, p0.z, 1};
        result.world_to_unit = inverse(multiply(unit_to_local, state_.transform));
        diagnostic("PBRT uniformgrid uses piecewise-constant scalar voxels in a bounded volume. Samples vary fastest in X.");
    }
    if (!media_.emplace(name, std::move(result)).second)
        throw std::invalid_argument("PBRT: duplicate medium name '" + name + "'.");
    if (type == "homogeneous") {
        diagnostic(
            "PBRT homogeneous media retain RGB sigma_a/sigma_s per meter and Henyey-Greenstein g on oriented inside/outside boundaries. Reference path transport integrates physical travel distances.");
    }
}

Point Reader::conductor_reflectance(Parameters const& p, std::string const& prefix) {
    auto const* eta = find(p, prefix + "eta");
    auto const* k = find(p, prefix + "k");
    auto const  is_rgb = [](Parameter const* value) { return value && (value->type == "rgb" || value->type == "color"); };
    if (is_rgb(eta) && is_rgb(k)) {
        auto const n = color(p, prefix + "eta", {}), extinction = color(p, prefix + "k", {});
        auto const fresnel = [](double e, double k) {
            return static_cast<float>(((e - 1) * (e - 1) + k * k) / ((e + 1) * (e + 1) + k * k));
        };
        diagnostic(
            "PBRT RGB conductor eta/k use per-channel normal-incidence reflectance; PBRT's RGB-to-spectral reconstruction is not reproduced.");
        return {fresnel(n.x, extinction.x), fresnel(n.y, extinction.y), fresnel(n.z, extinction.z)};
    }
    auto const resolve = [&](Parameter const* parameter, std::string const& name, std::string_view fallback) {
        if (!parameter)
            return *pbrt_spectrum::named(fallback);
        if (is_rgb(parameter)) {
            auto const rgb = color(p, name, {});
            if (rgb.x != rgb.y || rgb.x != rgb.z) {
                throw std::invalid_argument(
                    "PBRT: mixed spectral and chromatic RGB conductor eta/k require matching spectral data; independently averaging eta/k would give incorrect Fresnel reflectance.");
            }
            return pbrt_spectrum::constant(rgb.x);
        }
        return spectrum(*parameter, name);
    };
    auto const n = resolve(eta, prefix + "eta", "metal-Cu-eta");
    auto const extinction = resolve(k, prefix + "k", "metal-Cu-k");
    diagnostic(
        "PBRT conductor eta/k Fresnel reflectance is evaluated per wavelength before D65/CIE integration to native metallic F0; angular spectral behavior is approximated by the native RGB BSDF.");
    return spectral_rgb(pbrt_spectrum::conductor_reflectance(n, extinction), pbrt_spectrum::Use::Reflectance);
}

Texture Reader::texture(Parameters const& p, std::string const& name, Point fallback, bool is_scalar) {
    auto const* entry = find(p, name);
    if (entry && entry->type == "texture") {
        auto const key = string(p, name);
        auto const found = textures_.find({key, is_scalar});
        if (found == textures_.end())
            throw std::invalid_argument("PBRT: undefined " + std::string(is_scalar ? "float" : "spectrum") + " texture '" + key + "'.");
        return found->second;
    }
    if (is_scalar && entry && (entry->type == "float" || entry->type == "integer")) {
        float const value = scalar(p, name, fallback.x);
        return {.factor = {value, value, value}, .scalar = true};
    }
    return {.factor = color(p, name, fallback), .scalar = is_scalar};
}

Texture Reader::image_texture(Path const& path, bool linear, Mapping mapping) {
    std::shared_ptr<ImageAsset const> image;
    auto const                        key = std::pair{path, linear};
    if (auto const found = images_.find(key); found != images_.end()) {
        image = found->second;
    } else {
        platform::MappedFile data;
        try {
            data = bytes(path, true);
        } catch (MissingTextureDependency const& error) {
            if (!result_.import_options.allow_missing_textures)
                throw;
            diagnostic(std::string(error.what()) + ". Imported without the texture; repair its native material or relink the source.");
            if (!std::ranges::contains(result_.missing_images, path)) {
                result_.missing_images.push_back(path);
            }
            return {.missing = true};
        }
        static_cast<void>(platform::decode_texture_image(data.bytes(), 1));
        image = std::make_shared<ImageAsset const>(ImageAsset::imported(data.bytes()));
        images_.emplace(key, image);
        result_.images.push_back({image, path_text(path.stem()), "path:" + path_text(path) + (linear ? ":linear" : ":srgb"),
                                  linear ? TextureColorSpace::Linear : TextureColorSpace::SRgb});
    }
    Texture result{.binding = {.image = std::move(image), .color_space = linear ? TextureColorSpace::Linear : TextureColorSpace::SRgb},
                   .mapping = mapping};
    result.binding.transform.scale = {mapping.u, mapping.v};
    result.binding.transform.offset = {mapping.du, 1.F - mapping.v - mapping.dv};
    return result;
}

Texture Reader::bake_texture(std::string const& name, std::string const& key, std::span<Texture const> inputs,
                             std::function<Point(std::span<Point const>)> const& evaluate, bool scalar, bool normalize,
                             std::function<float(std::span<Point const>)> const& coverage) {
    if (std::ranges::any_of(inputs, &Texture::missing)) {
        diagnostic("PBRT omitted the bake for " + name + " because an input image is missing.");
        return {.missing = true};
    }
    auto const         first = std::ranges::find_if(inputs, [](Texture const& input) { return bool(input.binding.image); });
    std::vector<Point> values(inputs.size());
    if (first == inputs.end() && !coverage) {
        std::ranges::transform(inputs, values.begin(), [](Texture const& input) { return input.factor; });
        return {.factor = evaluate(values), .scalar = scalar};
    }
    struct Image {
        std::shared_ptr<core::LinearImage const> pixels;
        bool                                     alpha = false;
    };
    std::vector<Image>                 decoded(inputs.size());
    std::map<ImageAsset const*, Image> cache;
    unsigned                           width = 1, height = 1;
    for (std::size_t i = 0; i < inputs.size(); ++i) {
        auto const& binding = inputs[i].binding;
        if (!binding.image)
            continue;
        if (binding.transform != first->binding.transform || binding.texcoord != first->binding.texcoord ||
            binding.address_u != first->binding.address_u || binding.address_v != first->binding.address_v) {
            throw std::invalid_argument(
                "PBRT: nested texture images with different UV mappings or wrap modes need baking to a common map before import.");
        }
        auto [entry, inserted] = cache.try_emplace(binding.image.get());
        if (inserted) {
            auto pixels = platform::is_hdr_image(binding.image->bytes()) ? platform::decode_hdr_image(binding.image->bytes(), false)
                                                                         : platform::decode_texture_unorm(binding.image->bytes());
            bool alpha = false;
            for (std::size_t c = 3; c < pixels.pixels.size(); c += 4)
                alpha |= pixels.pixels[c] != 1;
            entry->second = {std::make_shared<core::LinearImage const>(std::move(pixels)), alpha};
        }
        decoded[i] = entry->second;
        float const resize = std::min(1.F, 4096.F / float(std::max(decoded[i].pixels->width, decoded[i].pixels->height)));
        width = std::max(width, std::max(1U, static_cast<unsigned>(std::lround(float(decoded[i].pixels->width) * resize))));
        height = std::max(height, std::max(1U, static_cast<unsigned>(std::lround(float(decoded[i].pixels->height) * resize))));
    }
    auto const            count = std::size_t(width) * height;
    constexpr std::size_t maximum_baked_pixels = 64U * 1024U * 1024U;
    if (count > maximum_baked_pixels - baked_pixels_)
        throw std::invalid_argument("PBRT derived textures exceed the 64-million-pixel import budget.");
    baked_pixels_ += count;
    auto const address = [](int coordinate, unsigned extent, TextureAddress mode) {
        int const n = static_cast<int>(extent);
        if (mode == TextureAddress::Clamp)
            return std::clamp(coordinate, 0, n - 1);
        int const period = mode == TextureAddress::Mirror ? n * 2 : n;
        coordinate %= period;
        if (coordinate < 0)
            coordinate += period;
        return coordinate < n ? coordinate : period - coordinate - 1;
    };
    auto const decode = [](float f, TextureColorSpace encoding) {
        return encoding != TextureColorSpace::SRgb ? f : f <= .04045F ? f / 12.92F : std::pow((f + .055F) / 1.055F, 2.4F);
    };
    auto const sample = [&](std::size_t i, unsigned x, unsigned y) {
        auto const& input = inputs[i];
        if (!decoded[i].pixels)
            return input.factor;
        auto const& image = *decoded[i].pixels;
        float const sx = (float(x) + .5F) * float(image.width) / float(width) - .5F;
        float const sy = (float(y) + .5F) * float(image.height) / float(height) - .5F;
        int const   ix = static_cast<int>(std::floor(sx)), iy = static_cast<int>(std::floor(sy));
        auto const  texel = [&](int px, int py) {
            auto const offset = (std::size_t(address(py, image.height, input.binding.address_v)) * image.width +
                                 std::size_t(address(px, image.width, input.binding.address_u))) *
                                4;
            auto const channel = [&](unsigned c) { return decode(image.pixels[offset + c], input.binding.color_space); };
            Point      value{channel(0), channel(1), channel(2)};
            if (input.scalar) {
                float const f = decoded[i].alpha ? channel(3) : (value.x + value.y + value.z) / 3.F;
                value = {f, f, f};
            }
            return value;
        };
        float const tx = sx - float(ix), ty = sy - float(iy);
        auto const  a = add(scale(texel(ix, iy), 1 - tx), scale(texel(ix + 1, iy), tx));
        auto const  b = add(scale(texel(ix, iy + 1), 1 - tx), scale(texel(ix + 1, iy + 1), tx));
        auto const  value = add(scale(a, 1 - ty), scale(b, ty));
        return Point{value.x * input.factor.x, value.y * input.factor.y, value.z * input.factor.z};
    };
    auto const pixel = [&](unsigned x, unsigned y) {
        for (std::size_t i = 0; i < inputs.size(); ++i)
            values[i] = sample(i, x, y);
        auto const value = evaluate(values);
        for (float f : {value.x, value.y, value.z}) {
            if (!std::isfinite(f) || (!scalar && f < 0))
                throw std::invalid_argument("PBRT: derived texture produced a negative or nonfinite value.");
        }
        return value;
    };
    if (scalar) {
        core::LinearImage output{width, height, std::vector<float>(count * 4U, 1.F)};
        for (unsigned y = 0; y < height; ++y)
            for (unsigned x = 0; x < width; ++x) {
                float const value = pixel(x, y).x;
                auto const  i = (std::size_t(y) * width + x) * 4U;
                output.pixels[i] = output.pixels[i + 1U] = output.pixels[i + 2U] = value;
            }
        Texture result{.binding = first->binding, .mapping = first->mapping, .scalar = true};
        result.binding.image = std::make_shared<ImageAsset const>(ImageAsset::imported(platform::encode_pfm(output)));
        result.binding.color_space = TextureColorSpace::Linear;
        result_.images.push_back({result.binding.image, name, key, TextureColorSpace::Linear});
        diagnostic(
            "PBRT float texture expressions are baked to linear float maps up to 4096 pixels per edge; subsequent filtering follows native texture settings.");
        return result;
    }
    Point factor = normalize ? Point{} : Point{1, 1, 1};
    for (unsigned y = 0; y < height; ++y)
        for (unsigned x = 0; x < width; ++x) {
            auto const value = pixel(x, y);
            factor = {std::max(factor.x, value.x), std::max(factor.y, value.y), std::max(factor.z, value.z)};
        }
    platform::RgbaImage output{width, height, std::vector<std::uint8_t>(count * 4)};
    auto const          encode = [](float f) { return static_cast<std::uint8_t>(std::lround(std::clamp(f, 0.F, 1.F) * 255.F)); };
    for (unsigned y = 0; y < height; ++y)
        for (unsigned x = 0; x < width; ++x) {
            auto const value = pixel(x, y);
            auto const i = (std::size_t(y) * width + x) * 4;
            output.pixels[i] = encode(factor.x > 0 ? value.x / factor.x : 0);
            output.pixels[i + 1] = encode(factor.y > 0 ? value.y / factor.y : 0);
            output.pixels[i + 2] = encode(factor.z > 0 ? value.z / factor.z : 0);
            output.pixels[i + 3] = encode(coverage ? bounded(coverage(values), 0, 1, "derived texture alpha") : 1.F);
        }
    Texture result{.factor = factor,
                   .binding = first != inputs.end() ? first->binding : TextureBinding{},
                   .mapping = first != inputs.end() ? first->mapping : Mapping{},
                   .scalar = scalar};
    result.binding.image = std::make_shared<ImageAsset const>(ImageAsset::imported(platform::encode_texture_png(output)));
    result.binding.color_space = TextureColorSpace::Linear;
    result_.images.push_back({result.binding.image, name, key, TextureColorSpace::Linear});
    diagnostic(
        "PBRT derived material textures are baked to linear 8-bit native maps up to 4096 pixels per edge; nonlinear operations and mip filtering are approximate.");
    return result;
}

void Reader::define_texture(std::string const& name, std::string const& category, std::string const& type, Parameters const& p) {
    if (category != "float" && category != "spectrum")
        throw std::invalid_argument("PBRT: invalid texture value type.");
    bool const    is_scalar = category == "float";
    auto const    texture_key = "texture:" + name + ":" + category;
    Mapping const mapping{scalar(p, "uscale", 1), scalar(p, "vscale", 1), scalar(p, "udelta", 0), scalar(p, "vdelta", 0)};
    if (string(p, "mapping", "uv") != "uv")
        throw std::invalid_argument("PBRT: non-UV procedural texture mapping must be baked before import.");
    Texture result;
    if (type == "constant") {
        result = texture(p, "value", {1, 1, 1}, is_scalar);
    } else if (type == "imagemap") {
        auto const path = relative(string(p, "filename"));
        auto       extension = path_text(path.extension());
        std::ranges::transform(extension, extension.begin(),
                               [](unsigned char c) { return static_cast<char>(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c); });
        // Match PBRT-v4's ImageTexture::Create for both float and spectrum:
        // PNG defaults to sRGB; all other source formats default to linear.
        auto const encoding = string(p, "encoding", extension == ".png" ? "sRGB" : "linear");
        if (encoding != "linear" && encoding != "sRGB") {
            throw std::invalid_argument("PBRT: custom texture encoding must be converted to sRGB or linear before import.");
        }
        bool const linear = encoding == "linear";
        result = image_texture(path, linear, mapping);
        float const factor = scalar(p, "scale", 1);
        if (factor < 0 && !is_scalar)
            throw std::invalid_argument("PBRT: negative image texture scale.");
        result.factor = {factor, factor, factor};
        auto const wrap = string(p, "wrap", "repeat");
        if (wrap == "clamp")
            result.binding.address_u = result.binding.address_v = TextureAddress::Clamp;
        else if (wrap != "repeat")
            throw std::invalid_argument("PBRT: unsupported imagemap wrapping '" + wrap + "'.");
        auto const filter = string(p, "filter", "bilinear");
        if (filter != "bilinear" && filter != "trilinear" && filter != "ewa" && filter != "point") {
            throw std::invalid_argument("PBRT: unknown image filter '" + filter + "'.");
        }
        if (filter != "bilinear" || find(p, "maxanisotropy")) {
            diagnostic(
                "PBRT imagemap filter/anisotropy settings use native texture filtering; float image conversion follows PBRT's bilinear RGB-average or varying-alpha convention.");
        }
        result.scalar = is_scalar;
        if (boolean(p, "invert", false) && result.binding.image) {
            std::array const inputs{result};
            result = bake_texture(
                name, texture_key + ":invert", inputs,
                [](std::span<Point const> values) {
                    return Point{std::max(0.F, 1.F - values[0].x), std::max(0.F, 1.F - values[0].y), std::max(0.F, 1.F - values[0].z)};
                },
                is_scalar);
        }
    } else if (type == "checkerboard") {
        if (scalar(p, "dimension", 2) != 2)
            throw std::invalid_argument("PBRT: 3D checkerboard textures must be baked before import.");
        auto const a = texture(p, "tex1", {}, is_scalar), b = texture(p, "tex2", {1, 1, 1}, is_scalar);
        if (a.missing || b.missing || a.binding.image || b.binding.image)
            throw std::invalid_argument("PBRT: nested checkerboard texture images must be baked before import.");
        platform::RgbaImage pixels{128, 128, {}};
        core::LinearImage   numeric{128, 128, {}};
        if (is_scalar)
            numeric.pixels.resize(128U * 128U * 4U, 1.F);
        else
            pixels.pixels.resize(128U * 128U * 4U);
        auto const encode = [](float value) {
            bounded(value, 0, 1, "checkerboard reflectance");
            // An sRGB texture preserves linear scene RGB through native sampling.
            float const srgb = value <= .0031308F ? 12.92F * value : 1.055F * std::pow(value, 1.F / 2.4F) - .055F;
            return static_cast<std::uint8_t>(std::lround(std::clamp(srgb, 0.F, 1.F) * 255.F));
        };
        for (unsigned y = 0; y < pixels.height; ++y)
            for (unsigned x = 0; x < pixels.width; ++x) {
                auto const c = ((x / 64U + (127U - y) / 64U) % 2U) == 0U ? a.factor : b.factor;
                auto const i = (std::size_t(y) * pixels.width + x) * 4U;
                if (is_scalar) {
                    numeric.pixels[i] = c.x;
                    numeric.pixels[i + 1] = c.y;
                    numeric.pixels[i + 2] = c.z;
                } else {
                    pixels.pixels[i] = encode(c.x);
                    pixels.pixels[i + 1] = encode(c.y);
                    pixels.pixels[i + 2] = encode(c.z);
                    pixels.pixels[i + 3] = 255;
                }
            }
        auto image = std::make_shared<ImageAsset const>(
            ImageAsset{is_scalar ? platform::encode_pfm(numeric) : platform::encode_texture_png(pixels)});
        auto const color_space = is_scalar ? TextureColorSpace::Linear : TextureColorSpace::SRgb;
        result_.images.push_back({image, name, texture_key, color_space});
        result.binding.image = std::move(image);
        result.binding.color_space = color_space;
        result.binding.transform.scale = {mapping.u * .5F, mapping.v * .5F};
        result.binding.transform.offset = {mapping.du * .5F, 1.F - mapping.v * .5F - mapping.dv * .5F};
        diagnostic("PBRT 2D checkerboards are rasterized to native 128x128 periodic textures; filtering follows native texture settings.");
    } else if (type == "scale") {
        auto const a = texture(p, "tex", {1, 1, 1}, is_scalar), b = texture(p, "scale", {1, 1, 1}, true);
        if (a.missing || b.missing) {
            result.missing = true;
        } else if (!b.binding.image) {
            result = a;
            result.factor =
                scale(a.factor, is_scalar ? b.factor.x : bounded(b.factor.x, 0, std::numeric_limits<float>::max(), "texture scale"));
        } else {
            std::array const inputs{a, b};
            result = bake_texture(
                name, texture_key + ":scale", inputs, [](std::span<Point const> values) { return scale(values[0], values[1].x); },
                is_scalar);
        }
    } else if (type == "mix") {
        std::array const inputs{texture(p, "tex1", {}, is_scalar), texture(p, "tex2", {1, 1, 1}, is_scalar),
                                texture(p, "amount", {.5F, .5F, .5F}, true)};
        result = bake_texture(
            name, texture_key + ":mix", inputs,
            [](std::span<Point const> values) {
                float const amount = bounded(values[2].x, 0, 1, "texture mix amount");
                return add(scale(values[0], 1 - amount), scale(values[1], amount));
            },
            is_scalar);
    } else {
        throw std::invalid_argument("PBRT: procedural texture '" + type + "' is unsupported; bake it to an imagemap.");
    }
    result.scalar = is_scalar;
    if (!textures_.emplace(std::pair{name, is_scalar}, std::move(result)).second)
        throw std::invalid_argument("PBRT: duplicate texture name '" + name + "'.");
}

void Reader::hair_material(SurfaceMaterial& surface, Parameters const& p) {
    // Keep source parameterizations out of the renderer. Resolve constant texture
    // expressions here, but never silently replace a spatial map with its scale.
    auto const constant = [&](std::string const& name, bool numeric) {
        auto const value = texture(p, name, {}, numeric);
        if (value.binding.image) {
            throw std::invalid_argument("PBRT: spatial hair parameter '" + name + "' requires a constant value.");
        }
        return value.factor;
    };
    auto const number_or = [&](std::string const& name, float fallback) {
        auto const* param = find(p, name);
        return param && param->type == "texture" ? constant(name, true).x : scalar(p, name, fallback);
    };
    auto const roughness = [&](std::string const& name) {
        float const value = number_or(name, .3F);
        float const clamped = std::clamp(value, .01F, 1.F);
        if (value != clamped) {
            diagnostic("PBRT hair " + name + " is clamped to [0.01, 1] following the source BSDF.");
        }
        return clamped;
    };
    surface.hair = true;
    // A transmitted ray has already traversed the strand in the BSDF.
    // The opposite wall of a tessellated tube must not scatter it again.
    surface.double_sided = false;
    surface.index_of_refraction = bounded(number_or("eta", 1.55F), 1, 3, "hair eta");
    surface.hair_beta_m = roughness("beta_m");
    surface.hair_beta_n = roughness("beta_n");
    surface.hair_alpha_degrees = bounded(number_or("alpha", 2), -90, 90, "hair cuticle tilt");

    bool const  pigments = find(p, "eumelanin") || find(p, "pheomelanin");
    auto const* reflectance = find(p, "reflectance") ? "reflectance" : find(p, "color") ? "color" : nullptr;
    if (find(p, "sigma_a")) {
        if (reflectance || pigments) {
            diagnostic("PBRT hair sigma_a overrides reflectance, color and melanin concentrations.");
        }
        surface.hair_absorption =
            find(p, "sigma_a")->type == "texture" ? constant("sigma_a", false) : color(p, "sigma_a", {}, pbrt_spectrum::Use::Coefficient);
    } else if (reflectance) {
        if (pigments || (find(p, "reflectance") && find(p, "color"))) {
            diagnostic("PBRT hair uses reflectance before color and melanin concentrations.");
        }
        auto const rgb = constant(reflectance, false);
        // PBRT-v4 HairBxDF::SigmaAFromReflectance, applied in linear RGB.
        // Black has infinite optical depth. Use a finite floor for native assets.
        float const b = surface.hair_beta_n;
        float const divisor = 5.969F + b * (-.215F + b * (2.532F + b * (-10.73F + b * (5.574F + .245F * b))));
        auto const  absorption = [divisor](float c) {
            float const depth = std::log(std::max(1.e-6F, bounded(c, 0, 1, "hair reflectance"))) / divisor;
            return depth * depth;
        };
        surface.hair_absorption = {absorption(rgb.x), absorption(rgb.y), absorption(rgb.z)};
    } else {
        float const eu = std::max(0.F, number_or("eumelanin", pigments ? 0.F : 1.3F));
        float const pheo = std::max(0.F, number_or("pheomelanin", 0.F));
        surface.hair_absorption = add(scale({.419F, .697F, 1.37F}, eu), scale({.187F, .4F, 1.05F}, pheo));
    }
    for (float channel : {surface.hair_absorption.x, surface.hair_absorption.y, surface.hair_absorption.z}) {
        bounded(channel, 0, std::numeric_limits<float>::max(), "hair absorption");
    }
    diagnostic("PBRT hair is converted to native RGB fiber absorption per strand radius. Spectral scattering is approximated.");
}

std::shared_ptr<Material const> Reader::material(std::string const& name, std::string const& key, std::string const& type,
                                                 Parameters const& p) {
    auto result = std::make_shared<Material>();
    result->name = name;
    result->key = key;
    auto&       surface = result->surface;
    float const default_reflectance = type == "diffusetransmission" ? .25F : .5F;
    auto const  reflectance =
        type == "hair" ? Texture{} : texture(p, "reflectance", {default_reflectance, default_reflectance, default_reflectance});
    surface.base_color = reflectance.factor;
    surface.base_color_texture = reflectance.binding;
    if (reflectance.missing) {
        result->missing_bindings.emplace_back("base_color_texture");
    }
    surface.double_sided = true;
    auto const rough = [&](TextureBinding& target, std::string const& prefix = "") {
        auto const common = texture(p, prefix + "roughness", {}, true);
        auto const u = find(p, prefix + "uroughness") ? texture(p, prefix + "uroughness", {}, true) : common;
        auto const v = find(p, prefix + "vroughness") ? texture(p, prefix + "vroughness", {}, true) : common;
        if (u.binding != v.binding || u.factor.x != v.factor.x || u.factor.y != v.factor.y || u.factor.z != v.factor.z) {
            diagnostic("PBRT anisotropic roughness is reduced to an isotropic geometric mean in the native material.");
        }
        // PBRT-v4 maps perceptual roughness to alpha with sqrt(r); native GGX
        // uses alpha=r*r. Preserve the distribution width, not the UI number.
        float const      exponent = boolean(p, "remaproughness", true) ? .25F : .5F;
        std::array const inputs{u, v};
        auto const       mapped = bake_texture(
            name + " roughness", "material:" + key + ":" + prefix + "roughness", inputs, [exponent](std::span<Point const> values) {
                float const a = bounded(values[0].x, 0, 1, "roughness"), b = bounded(values[1].x, 0, 1, "roughness");
                return Point{1, std::pow(std::sqrt(a * b), exponent), 1};
            });
        if (mapped.missing) {
            result->missing_bindings.emplace_back(&target == &surface.coat_roughness_texture ? "coat_roughness_texture"
                                                                                             : "metallic_roughness_texture");
        }
        target = mapped.binding;
        return mapped.factor.y;
    };
    if (type == "hair") {
        hair_material(surface, p);
    } else if (type == "diffuse") {
        surface.roughness = 1;
        surface.specular_factor = 0;
    } else if (type == "coateddiffuse") {
        surface.roughness = 1;
        surface.specular_factor = 0;
        surface.coat = 1;
        surface.coat_roughness = rough(surface.coat_roughness_texture);
        surface.index_of_refraction = index_of_refraction(p, "eta", 1.5F);
        diagnostic(
            "PBRT coated materials use the native clearcoat BSDF; PBRT layered multiple scattering and participating coating media are not reproduced.");
    } else if (type == "conductor" || type == "coatedconductor") {
        surface.metallic = 1;
        surface.roughness = rough(surface.metallic_roughness_texture, type == "coatedconductor" ? "conductor." : "");
        std::string const prefix = type == "coatedconductor" ? "conductor." : "";
        if (!find(p, prefix + "reflectance")) {
            surface.base_color = conductor_reflectance(p, prefix);
            surface.base_color_texture = {};
        } else if (!prefix.empty()) {
            auto const conductor = texture(p, prefix + "reflectance", {.5F, .5F, .5F});
            surface.base_color = conductor.factor;
            surface.base_color_texture = conductor.binding;
            if (conductor.missing) {
                result->missing_bindings.emplace_back("base_color_texture");
            }
        }
        if (type == "coatedconductor") {
            surface.coat = 1;
            surface.coat_roughness = rough(surface.coat_roughness_texture, "interface.");
            diagnostic(
                "PBRT coated materials use the native clearcoat BSDF; PBRT layered multiple scattering and participating coating media are not reproduced.");
        }
    } else if (type == "dielectric" || type == "thindielectric") {
        surface.base_color = {1, 1, 1};
        surface.roughness = type == "thindielectric" ? 0 : rough(surface.metallic_roughness_texture);
        surface.transmission = 1;
        surface.interface_ior = index_of_refraction(p, "eta", 1.5F, true);
        surface.interface_thin = type == "thindielectric";
        diagnostic(
            "PBRT dielectric eta is an oriented relative IOR, including ratios below one; ordinary interfaces refract, while thindielectric uses a zero-thickness two-interface sheet. Spectral IOR remains reduced to RGB.");
    } else if (type == "diffusetransmission") {
        surface.roughness = 1;
        surface.specular_factor = 0;
        auto const  transmission = texture(p, "transmittance", {.25F, .25F, .25F});
        float const factor = scalar(p, "scale", 1);
        auto const  convert = [&](Texture const& input, std::string const& suffix) {
            std::array const inputs{input};
            return bake_texture(
                name + suffix, "material:" + key + suffix, inputs,
                [factor](std::span<Point const> values) {
                    auto const value = scale(values[0], factor);
                    return Point{std::clamp(value.x, 0.F, 1.F), std::clamp(value.y, 0.F, 1.F), std::clamp(value.z, 0.F, 1.F)};
                },
                false, true);
        };
        auto const reflection = convert(reflectance, ":diffuse-reflection");
        auto const transmitted = convert(transmission, ":diffuse-transmission");
        if (transmitted.missing) {
            result->missing_bindings.emplace_back("diffuse_transmission_color_texture");
        }
        float const r = std::max({reflection.factor.x, reflection.factor.y, reflection.factor.z});
        float const t = std::max({transmitted.factor.x, transmitted.factor.y, transmitted.factor.z});
        // PBRT supplies independent R and T. The native material mixes two
        // bounded colors, so both effective lobes must be recovered after that mix.
        // Some spectrally complementary pairs cannot fit one scalar mix weight.
        if (r + t > 1.000001F) {
            throw std::invalid_argument(
                "PBRT: independent diffuse reflectance/transmittance require a native lobe representation beyond its bounded scalar mixture.");
        }
        float const total = std::min(r + t, 1.F);
        float const share = r + t > 0 ? t / (r + t) : 0;
        auto const  color = [total](Point value, float peak) {
            return peak > 0 ? Point{value.x / peak * total, value.y / peak * total, value.z / peak * total} : Point{};
        };
        surface.diffuse_transmission = share;
        surface.base_color = color(reflection.factor, r);
        surface.base_color_texture = reflection.binding;
        surface.diffuse_transmission_color = color(transmitted.factor, t);
        surface.diffuse_transmission_color_texture = transmitted.binding;
    } else if (type == "interface") {
        surface.null_interface = true;
        surface.base_color = {1, 1, 1};
        surface.transmission = 1;
        surface.specular_factor = 0;
    } else {
        throw std::invalid_argument("PBRT: material '" + type + "' has no native surface translation.");
    }
    for (float c : {surface.base_color.x, surface.base_color.y, surface.base_color.z})
        bounded(c, 0, 1, "reflectance");
    if (find(p, "normalmap")) {
        auto const normal = image_texture(relative(string(p, "normalmap")), true);
        surface.normal_texture = normal.binding;
        if (normal.missing) {
            result->missing_bindings.emplace_back("normal_texture");
        }
    }
    if (find(p, "displacement")) {
        if (find(p, "normalmap"))
            throw std::invalid_argument("PBRT materials must choose either a normal map or a displacement bump texture, not both.");
        std::array const inputs{texture(p, "displacement", {}, true)};
        auto             height = bake_texture(
            name + " bump height", "material:" + key + ":bump-height", inputs, [](std::span<Point const> values) { return values[0]; },
            true);
        if (height.missing) {
            result->missing_bindings.emplace_back("bump_texture");
            return result;
        }
        if (!height.binding.image) {
            core::LinearImage constant{1U, 1U, {height.factor.x, height.factor.x, height.factor.x, 1.F}};
            height.binding.image = std::make_shared<ImageAsset const>(ImageAsset{platform::encode_pfm(constant)});
            height.binding.color_space = TextureColorSpace::Linear;
            height.factor = {1, 1, 1};
            result_.images.push_back(
                {height.binding.image, name + " bump height", "material:" + key + ":bump-height", TextureColorSpace::Linear});
        }
        surface.bump_scale = height.factor.x;
        surface.bump_texture = height.binding;
        diagnostic(
            "PBRT material displacement is retained as a signed linear float bump height field in meters; native shading uses the surface UV metric and leaves mesh geometry unchanged.");
    }
    return result;
}

void Reader::finish_mesh(MeshAsset& mesh, std::optional<Mapping> const&, bool reversed) {
    if (mesh.vertices.empty() || mesh.indices.empty() || mesh.indices.size() % 3 != 0) {
        throw std::invalid_argument("PBRT: a shape needs complete nonempty triangles.");
    }
    if (mesh.vertices.size() > maximum_vertices)
        throw std::invalid_argument("PBRT geometry exceeds the native import budget.");
    bool const flat = std::ranges::any_of(mesh.vertices, [](auto const& v) { return dot(v.normal, v.normal) == 0; });
    if (flat) {
        if (mesh.indices.size() > maximum_vertices)
            throw std::invalid_argument("PBRT flat geometry exceeds the import budget.");
        MeshStream<MeshVertex> expanded;
        expanded.reserve(mesh.indices.size());
        for (std::size_t i = 0; i < mesh.indices.size(); i += 3) {
            auto const a = mesh.vertices.at(mesh.indices[i]), b = mesh.vertices.at(mesh.indices[i + 1]),
                       c = mesh.vertices.at(mesh.indices[i + 2]);
            auto const area = cross(subtract(b.position, a.position), subtract(c.position, a.position));
            // A collapsed triangle has no coverage, but source meshes may retain
            // it alongside ordinary faces. Only its unused shading frame needs
            // a deterministic finite direction; camera/light directions remain strict.
            auto const normal = area.x == 0 && area.y == 0 && area.z == 0 ? Point{0, 1, 0} : normalized(area);
            for (auto value : {a, b, c}) {
                if (dot(value.normal, value.normal) == 0)
                    value.normal = normal;
                mesh.indices[expanded.size()] = static_cast<std::uint32_t>(expanded.size());
                expanded.push_back(value);
            }
        }
        mesh.vertices = std::move(expanded);
    }
    std::vector<Point> tangents(mesh.vertices.size()), bitangents(mesh.vertices.size());
    for (auto& vertex : mesh.vertices)
        vertex.uv.y = 1 - vertex.uv.y;
    for (std::size_t i = 0; i < mesh.indices.size(); i += 3) {
        if (reversed)
            std::swap(mesh.indices[i + 1], mesh.indices[i + 2]);
        auto const  a = mesh.vertices.at(mesh.indices[i]), b = mesh.vertices.at(mesh.indices[i + 1]),
                    c = mesh.vertices.at(mesh.indices[i + 2]);
        auto const  e1 = subtract(b.position, a.position), e2 = subtract(c.position, a.position);
        float const u1 = b.uv.x - a.uv.x, v1 = b.uv.y - a.uv.y, u2 = c.uv.x - a.uv.x, v2 = c.uv.y - a.uv.y;
        float const determinant = u1 * v2 - u2 * v1;
        if (std::abs(determinant) > 1e-20F) {
            auto const t = scale(subtract(scale(e1, v2), scale(e2, v1)), 1 / determinant);
            auto const bitangent = scale(subtract(scale(e2, u1), scale(e1, u2)), 1 / determinant);
            for (unsigned j = 0; j < 3; ++j) {
                auto const index = mesh.indices[i + j];
                tangents[index] = add(tangents[index], t);
                bitangents[index] = add(bitangents[index], bitangent);
            }
        }
    }
    mesh.min = mesh.max = mesh.vertices.front().position;
    for (std::size_t i = 0; i < mesh.vertices.size(); ++i) {
        auto& vertex = mesh.vertices[i];
        vertex.normal = normalized(reversed ? scale(vertex.normal, -1) : vertex.normal);
        auto tangent = subtract(tangents[i], scale(vertex.normal, dot(tangents[i], vertex.normal)));
        if (dot(tangent, tangent) < 1e-20F)
            tangent = cross(std::abs(vertex.normal.y) < .9F ? Point{0, 1, 0} : Point{1, 0, 0}, vertex.normal);
        tangent = normalized(tangent);
        vertex.tangent = {tangent.x, tangent.y, tangent.z, dot(cross(vertex.normal, tangent), bitangents[i]) < 0 ? -1.F : 1.F};
        auto const p = vertex.position;
        mesh.min = {std::min(mesh.min.x, p.x), std::min(mesh.min.y, p.y), std::min(mesh.min.z, p.z)};
        mesh.max = {std::max(mesh.max.x, p.x), std::max(mesh.max.y, p.y), std::max(mesh.max.z, p.z)};
    }
}

Point interpolate(Point a, Point b, float t) { return {std::lerp(a.x, b.x, t), std::lerp(a.y, b.y, t), std::lerp(a.z, b.z, t)}; }

bool zero(Point v) { return v.x == 0 && v.y == 0 && v.z == 0; }

using Cubic = std::array<Point, 4>;

Cubic cubic_controls(std::span<Point const> points, bool bspline) {
    auto const a = points[0], b = points[1], c = points[2];
    if (points.size() == 3) {
        auto const start = bspline ? interpolate(a, b, .5F) : a;
        auto const end = bspline ? interpolate(b, c, .5F) : c;
        return {start, interpolate(start, b, 2.F / 3), interpolate(end, b, 2.F / 3), end};
    }
    auto const d = points[3];
    if (!bspline) {
        return {a, b, c, d};
    }
    // Uniform cubic B-spline span: endpoint basis weights are (1, 4, 1) / 6.
    return {interpolate(b, interpolate(a, c, .5F), 1.F / 3), interpolate(b, c, 1.F / 3), interpolate(c, b, 1.F / 3),
            interpolate(c, interpolate(b, d, .5F), 1.F / 3)};
}

Point endpoint_tangent(Cubic const& curve, bool end) {
    for (unsigned step = 1; step < curve.size(); ++step) {
        auto const delta = end ? subtract(curve.back(), curve[curve.size() - 1 - step]) : subtract(curve[step], curve.front());
        if (!zero(delta)) {
            return normalized(delta);
        }
    }
    return {};
}

float curve_length(Point v) { return std::hypot(v.x, v.y, v.z); }

// Distance to a convex set is convex. Bounding both internal control
// points against the finite chord also bounds the whole Bezier span.
struct ChordFit {
    float deviation_bound;
    bool  flat;
};
ChordFit curve_chord_fit(Cubic const& curve, float width) {
    auto const  chord = subtract(curve.back(), curve.front());
    auto const  length = curve_length(chord);
    auto const  axis = length > 0 ? normalized(chord) : Point{};
    float const tolerance = std::clamp(width * .25F, length * .1F, length * .2F);
    float       bound = 0;
    for (unsigned i = 1; i < curve.size() - 1; ++i) {
        auto const offset = subtract(curve[i], curve.front());
        auto const distance = curve_length(subtract(offset, scale(axis, std::clamp(dot(axis, offset), 0.F, length))));
        if (!std::isfinite(distance))
            throw std::invalid_argument("PBRT: nonfinite curve deviation.");
        bound = std::max(bound, distance);
    }
    return {bound, bound <= tolerance};
}

CurveProfile Reader::sample_curve(Parameters const& p) {
    auto const type = string(p, "type", "flat");
    if (type != "cylinder") {
        throw std::invalid_argument("PBRT: curve type '" + type +
                                    "' needs a native ribbon or baked triangle mesh; only cylinders convert.");
    }
    auto const basis = string(p, "basis", "bezier");
    bool const bspline = basis == "bspline";
    if (!bspline && basis != "bezier") {
        throw std::invalid_argument("PBRT: curve basis must be bezier or bspline.");
    }
    auto const  authored_degree = scalar(p, "degree", 3);
    auto const* degree_parameter = find(p, "degree");
    if ((authored_degree != 2 && authored_degree != 3) || (degree_parameter && degree_parameter->type != "integer")) {
        throw std::invalid_argument("PBRT: curve degree must be integer 2 or 3.");
    }
    auto const  degree = static_cast<std::size_t>(authored_degree);
    auto const* positions = find(p, "P");
    if (!positions || (positions->type != "point3" && positions->type != "point") || positions->values.size() % 3 != 0 ||
        positions->values.size() / 3 <= degree || (!bspline && (positions->values.size() / 3 - 1) % degree != 0)) {
        throw std::invalid_argument("PBRT: curve has an invalid number or type of P control points for its degree and basis.");
    }
    float const width = scalar(p, "width", 1), width0 = scalar(p, "width0", width), width1 = scalar(p, "width1", width);
    if (width0 < 0 || width1 < 0 || std::max(width0, width1) == 0) {
        throw std::invalid_argument("PBRT: curve widths must be nonnegative and at least one endpoint must have positive width.");
    }

    curve_controls_.resize(positions->values.size() / 3);
    for (std::size_t i = 0; i < curve_controls_.size(); ++i) {
        curve_controls_[i] = {number(positions->values[i * 3]), number(positions->values[i * 3 + 1]), number(positions->values[i * 3 + 2])};
    }
    auto const count = bspline ? curve_controls_.size() - degree : (curve_controls_.size() - 1) / degree;
    auto const stride = bspline ? 1U : degree;
    curve_samples_.clear();
    float const maximum_width = std::max(width0, width1);
    auto const  subdivide = [&](auto const& self, Cubic const& curve, float u0, float u1, unsigned depth) -> void {
        auto const fit = curve_chord_fit(curve, maximum_width);
        if (depth < 5 && !fit.flat) {
            auto const a = interpolate(curve[0], curve[1], .5F), b = interpolate(curve[1], curve[2], .5F),
                       c = interpolate(curve[2], curve[3], .5F);
            auto const d = interpolate(a, b, .5F), e = interpolate(b, c, .5F), midpoint = interpolate(d, e, .5F);
            auto const u_mid = (u0 + u1) * .5F;
            self(self, {curve[0], a, d, midpoint}, u0, u_mid, depth + 1);
            self(self, {midpoint, e, c, curve[3]}, u_mid, u1, depth + 1);
        } else if (!zero(subtract(curve.back(), curve_samples_.back().position))) {
            if (curve_samples_.size() >= maximum_curve_batch_vertices / 5) {
                throw std::invalid_argument("PBRT: an individual curve exceeds the native mesh batch budget.");
            }
            curve_loose_spans_ += fit.deviation_bound > maximum_width;
            curve_capped_spans_ += !fit.flat;
            curve_max_width_ratio_ = std::max(curve_max_width_ratio_, static_cast<double>(fit.deviation_bound) / maximum_width);
            curve_samples_.push_back({curve.back(), endpoint_tangent(curve, true), u1});
        }
    };
    for (std::size_t i = 0; i < count; ++i) {
        auto const curve = cubic_controls(std::span(curve_controls_).subspan(i * stride, degree + 1), bspline);
        auto const start = endpoint_tangent(curve, false);
        if (zero(start)) {
            continue;
        }
        float const u0 = static_cast<float>(i) / static_cast<float>(count), u1 = static_cast<float>(i + 1) / static_cast<float>(count);
        if (curve_samples_.empty()) {
            curve_samples_.push_back({curve.front(), start, 0});
        } else {
            auto const join = add(curve_samples_.back().tangent, start);
            if (dot(join, join) > 1e-8F) {
                curve_samples_.back().tangent = normalized(join);
            }
        }
        subdivide(subdivide, curve, u0, u1, 0);
    }
    if (curve_samples_.size() < 2) {
        throw std::invalid_argument("PBRT: the curve centerline has zero length.");
    }
    curve_samples_.back().u = 1;
    float length = 0;
    for (std::size_t i = 1; i < curve_samples_.size(); ++i) {
        length += curve_length(subtract(curve_samples_[i].position, curve_samples_[i - 1].position));
    }
    return {width0, width1, maximum_width <= length * .1F ? 4U : 8U};
}

void Reader::append_curve(MeshAsset& mesh, CurveProfile const& profile) {
    auto const samples = curve_samples_.size();
    auto const stride = profile.sides + 1;
    auto const vertices = samples * stride;
    auto const indices = ((samples - 1) * 2 - (profile.width0 == 0) - (profile.width1 == 0)) * 3 * profile.sides;
    auto const bytes = vertices * sizeof(MeshVertex) + indices * sizeof(std::uint32_t);
    if (vertices > maximum_curve_batch_vertices) {
        throw std::invalid_argument("PBRT: tessellated curve geometry exceeds the native import budget.");
    }
    curve_bytes_ += bytes;
    ++curve_count_;
    mesh.texcoord_mask = 1;
    constexpr float                                  diagonal = .7071067811865475F;
    constexpr std::array<std::pair<float, float>, 9> circle = {{{1, 0},
                                                                {diagonal, diagonal},
                                                                {0, 1},
                                                                {-diagonal, diagonal},
                                                                {-1, 0},
                                                                {-diagonal, -diagonal},
                                                                {0, -1},
                                                                {diagonal, -diagonal},
                                                                {1, 0}}};
    Point                                            radial{};
    float                                            previous_radius = 0;
    for (auto const& sample : curve_samples_) {
        auto const tangent = sample.tangent;
        // Project the previous ring frame onto the next normal plane to avoid
        // discontinuous twists when the centerline changes direction.
        radial = subtract(radial, scale(tangent, dot(radial, tangent)));
        if (dot(radial, radial) < 1e-8F) {
            radial = cross(std::abs(tangent.y) < .9F ? Point{0, 1, 0} : Point{1, 0, 0}, tangent);
        }
        radial = normalized(radial);
        auto const  second = cross(tangent, radial);
        float const radius = std::lerp(profile.width0, profile.width1, sample.u) * .5F;
        auto const  ring = static_cast<std::uint32_t>(mesh.vertices.size());
        bool        representable_width = false;
        for (unsigned i = 0; i < stride; ++i) {
            auto const [x, y] = circle[i * (8 / profile.sides)];
            auto const normal = add(scale(radial, x), scale(second, y));
            auto const position = add(sample.position, scale(normal, radius));
            if (!std::isfinite(position.x) || !std::isfinite(position.y) || !std::isfinite(position.z)) {
                throw std::invalid_argument("PBRT: curve vertex position exceeds the native coordinate range.");
            }
            representable_width |= !zero(subtract(position, sample.position));
            if (mesh.vertices.empty()) {
                mesh.min = mesh.max = position;
            }
            mesh.min = {std::min(mesh.min.x, position.x), std::min(mesh.min.y, position.y), std::min(mesh.min.z, position.z)};
            mesh.max = {std::max(mesh.max.x, position.x), std::max(mesh.max.y, position.y), std::max(mesh.max.z, position.z)};
            mesh.vertices.push_back({.position = position,
                                     .normal = state_.reversed ? scale(normal, -1) : normal,
                                     .uv = {sample.u, 1 - static_cast<float>(i) / static_cast<float>(profile.sides)},
                                     .tangent = {tangent.x, tangent.y, tangent.z, state_.reversed ? -1.F : 1.F}});
        }
        if (!representable_width && std::lerp(profile.width0, profile.width1, sample.u) > 0) {
            throw std::invalid_argument("PBRT: curve width is too small to represent at its object-space position.");
        }
        if (sample.u != 0) {
            auto const triangle = [&](std::uint32_t a, std::uint32_t b, std::uint32_t c) {
                if (state_.reversed) {
                    std::swap(b, c);
                }
                mesh.indices.insert(mesh.indices.end(), {a, b, c});
            };
            for (unsigned i = 0; i < profile.sides; ++i) {
                auto const a = ring - stride + i, b = ring + i;
                if (previous_radius > 0) {
                    triangle(a, a + 1, b + 1);
                }
                if (radius > 0) {
                    triangle(a, b + 1, b);
                }
            }
        }
        previous_radius = radius;
    }
}

void Reader::finish_curve_batch() {
    if (curve_batch_) {
        auto& geometry = *curve_batch_->mesh;
        staging_.stage(geometry);
        curve_batch_.reset();
    }
}

MeshAsset Reader::mesh(std::string const& type, Parameters const& p) {
    if (type == "plymesh")
        return decode_ply(bytes(relative(string(p, "filename"))).bytes());
    MeshAsset result;
    if (type == "trianglemesh" || type == "bilinearmesh") {
        auto const* positions = find(p, "P");
        if (!positions || positions->type != "point3" || positions->values.size() % 3 || positions->values.size() < 9 ||
            positions->values.size() / 3 > maximum_vertices)
            throw std::invalid_argument("PBRT mesh needs valid point3 P vertices.");
        result.vertices.resize(positions->values.size() / 3);
        for (std::size_t i = 0; i < result.vertices.size(); ++i) {
            result.vertices[i].position = {number(positions->values[i * 3]), number(positions->values[i * 3 + 1]),
                                           number(positions->values[i * 3 + 2])};
        }
        if (auto const* normals = find(p, "N")) {
            if (normals->type != "normal" || normals->values.size() != positions->values.size())
                throw std::invalid_argument("PBRT mesh normal count/type differs from its vertices.");
            for (std::size_t i = 0; i < result.vertices.size(); ++i) {
                Point const normal{number(normals->values[i * 3]), number(normals->values[i * 3 + 1]), number(normals->values[i * 3 + 2])};
                result.vertices[i].normal = normal.x == 0 && normal.y == 0 && normal.z == 0 ? Point{} : normalized(normal);
                if (normal.x == 0 && normal.y == 0 && normal.z == 0)
                    diagnostic("PBRT zero-length authored mesh normals are reconstructed from their triangle geometry.");
            }
        }
        if (auto const* uv = find(p, "uv")) {
            if ((uv->type != "point2" && uv->type != "float") || uv->values.size() != result.vertices.size() * 2)
                throw std::invalid_argument("PBRT mesh UV count/type differs from its vertices.");
            result.texcoord_mask = 1;
            for (std::size_t i = 0; i < result.vertices.size(); ++i)
                result.vertices[i].uv = {number(uv->values[i * 2]), number(uv->values[i * 2 + 1])};
        }
        if (auto const* indices = find(p, "indices")) {
            std::size_t const arity = type == "bilinearmesh" ? 4 : 3;
            if (indices->type != "integer" || indices->values.size() % arity)
                throw std::invalid_argument("PBRT shape indices have the wrong type or arity.");
            MeshStream<std::uint32_t> source;
            source.reserve(indices->values.size());
            for (auto const& token : indices->values) {
                std::uint32_t index = 0;
                auto const    parsed = std::from_chars(token.text.data(), token.text.data() + token.text.size(), index);
                if (token.quoted || parsed.ec != std::errc{} || parsed.ptr != token.text.data() + token.text.size() ||
                    index >= result.vertices.size()) {
                    throw std::invalid_argument("PBRT mesh index is invalid or out of range.");
                }
                source.push_back(index);
            }
            if (arity == 3)
                result.indices = std::move(source);
            else {
                for (std::size_t i = 0; i < source.size(); i += 4)
                    result.indices.insert(result.indices.end(),
                                          {source[i], source[i + 1], source[i + 3], source[i], source[i + 3], source[i + 2]});
                diagnostic(
                    "PBRT bilinear patches are triangulated; curved nonplanar patches are approximated by their two corner triangles.");
            }
        } else if (result.vertices.size() == 3 && type == "trianglemesh")
            result.indices = {0, 1, 2};
        else if (result.vertices.size() == 4 && type == "bilinearmesh")
            result.indices = {0, 1, 3, 0, 3, 2};
        else
            throw std::invalid_argument("PBRT mesh is missing its index list.");
        return result;
    }
    if (type != "sphere" && type != "cylinder" && type != "disk") {
        throw std::invalid_argument("PBRT: shape '" + type + "' needs a supported triangle/PLY conversion before import.");
    }
    float const    radius = bounded(scalar(p, "radius", 1), .000001F, 1e12F, "shape radius");
    float const    phi_max = bounded(scalar(p, "phimax", 360), .000001F, 360, "shape phimax") * pi / 180;
    unsigned const columns = 64, rows = type == "sphere" ? 32U : 1U;
    float          z_min = type == "sphere" ? -radius : -1, z_max = type == "sphere" ? radius : 1;
    if (type != "disk") {
        z_min = scalar(p, "zmin", z_min);
        z_max = scalar(p, "zmax", z_max);
        if (z_min >= z_max || (type == "sphere" && (z_min < -radius || z_max > radius)))
            throw std::invalid_argument("PBRT clipped shape has invalid z bounds.");
    }
    float const inner = bounded(scalar(p, "innerradius", 0), 0, radius, "disk inner radius");
    if (type == "disk" && inner == radius)
        throw std::invalid_argument("PBRT disk has zero area.");
    float const theta_min = type == "sphere" ? std::acos(z_max / radius) : 0;
    float const theta_max = type == "sphere" ? std::acos(z_min / radius) : 0;
    for (unsigned y = 0; y <= rows; ++y)
        for (unsigned x = 0; x <= columns; ++x) {
            float const u = float(x) / columns, v = float(y) / rows, phi = u * phi_max;
            float       r = radius, z = z_min + v * (z_max - z_min);
            Point       normal{std::cos(phi), std::sin(phi), 0};
            if (type == "sphere") {
                float const theta = theta_min + v * (theta_max - theta_min);
                r = radius * std::sin(theta);
                z = radius * std::cos(theta);
                if ((y == 0 && z_max == radius) || (y == rows && z_min == -radius))
                    r = 0;
                normal = {std::cos(phi) * r / radius, std::sin(phi) * r / radius, z / radius};
            } else if (type == "disk") {
                r = radius + v * (inner - radius);
                z = scalar(p, "height", 0);
                normal = {0, 0, 1};
            }
            result.vertices.push_back({.position = {r * std::cos(phi), r * std::sin(phi), z}, .normal = normal, .uv = {u, v}});
        }
    auto const triangle = [&](std::uint32_t a, std::uint32_t b, std::uint32_t c) {
        auto const& va = result.vertices[a];
        auto const& vb = result.vertices[b];
        auto const& vc = result.vertices[c];
        auto const  n = cross(subtract(vb.position, va.position), subtract(vc.position, va.position));
        if (dot(n, n) == 0)
            return;
        if (dot(n, add(add(va.normal, vb.normal), vc.normal)) < 0)
            std::swap(b, c);
        result.indices.insert(result.indices.end(), {a, b, c});
    };
    for (unsigned y = 0; y < rows; ++y)
        for (unsigned x = 0; x < columns; ++x) {
            auto const a = y * (columns + 1) + x, b = a + 1, c = a + columns + 1, d = c + 1;
            triangle(a, b, d);
            triangle(a, d, c);
        }
    result.texcoord_mask = 1;
    diagnostic("PBRT analytic spheres/cylinders/disks are tessellated to native meshes (64 radial segments, 32 sphere rings).");
    return result;
}

void Reader::instance(Shape shape) {
    if (object_) {
        objects_.at(*object_).push_back(std::move(shape));
        return;
    }
    result_.nodes.push_back({.name = shape.name, .parent = {}, .mesh = shape.mesh, .transform = shape.transform});
    auto const& source = result_.mesh_sources.at(shape.mesh);
    for (auto primitive : source.primitives)
        result_.instances.push_back({shape.name, primitive, shape.transform});
}

void Reader::shape(std::string const& type, Parameters const& p, std::string const& key) {
    if (find(p, "displacement")) {
        throw std::invalid_argument(
            "PBRT: shape displacement changes mesh geometry and requires adaptive tessellation; bake displaced geometry before import.");
    }
    auto const                 material = state_.material;
    std::shared_ptr<MeshAsset> geometry;
    if (type == "curve") {
        auto const profile = sample_curve(p);
        auto const vertices = curve_samples_.size() * (profile.sides + 1);
        bool const batchable = !state_.emitter && !find(p, "alpha");
        if (curve_batch_ && (!batchable || curve_batch_->count == curves_per_batch ||
                             vertices > maximum_curve_batch_vertices - curve_batch_->mesh->vertices.size())) {
            finish_curve_batch();
        }
        if (curve_batch_) {
            append_curve(*curve_batch_->mesh, profile);
            ++curve_batch_->count;
            return;
        }
        geometry = std::make_shared<MeshAsset>();
        append_curve(*geometry, profile);
        ++curve_mesh_count_;
        if (batchable) {
            curve_batch_ = CurveBatch{geometry};
        }
    } else {
        finish_curve_batch();
        geometry = std::make_shared<MeshAsset>(mesh(type, p));
        finish_mesh(*geometry, material->mapping, state_.reversed);
    }
    auto surface = std::make_shared<SurfaceMaterial>(material->surface);
    auto missing = material->missing_bindings;
    if (state_.emitter) {
        surface->emission = state_.emission;
        surface->emissive_texture = state_.emission_texture;
        if (state_.missing_emission) {
            missing.emplace_back("emissive_texture");
        }
        surface->double_sided = state_.two_sided;
    }
    std::string material_key = state_.emitter ? material->key + ":emitter:" + key : material->key;
    if (state_.inside_medium != state_.outside_medium) {
        auto const inside = medium(state_.inside_medium), outside = medium(state_.outside_medium);
        surface->medium_interface = true;
        surface->medium_inside_absorption = inside.absorption;
        surface->medium_inside_scattering = inside.scattering;
        surface->medium_inside_anisotropy = inside.anisotropy;
        surface->medium_outside_absorption = outside.absorption;
        surface->medium_outside_scattering = outside.scattering;
        surface->medium_outside_anisotropy = outside.anisotropy;
        surface->medium_inside_spectrum = inside.optical_curve;
        surface->medium_outside_spectrum = outside.optical_curve;
        if (inside.density || outside.density) {
            auto const place = [&](Medium const& medium) -> std::shared_ptr<DensityField const> {
                if (!medium.density) {
                    return {};
                }
                DensityField field{medium.density, multiply(state_.transform, medium.world_to_unit)};
                validate_density_field(field);
                return std::make_shared<DensityField const>(std::move(field));
            };
            surface->medium_inside_density = place(inside);
            surface->medium_outside_density = place(outside);
            // Field coordinates are relative to the shape. Sharing an authored
            // BSDF across differently placed shapes must not alias their frames.
            material_key += ":density:" + key;
        }
        // A named BSDF may border different media in separate attribute scopes.
        // Length-prefix source keys so reimport cannot alias distinct pairs.
        material_key +=
            ":media:" + std::to_string(inside.key.size()) + ":" + inside.key + ":" + std::to_string(outside.key.size()) + ":" + outside.key;
    } else if (!state_.inside_medium.empty()) {
        static_cast<void>(medium(state_.inside_medium));
    }
    if (find(p, "alpha")) {
        auto const coverage = texture(p, "alpha", {1, 1, 1}, true);
        if (coverage.missing || std::ranges::contains(missing, "base_color_texture")) {
            missing.emplace_back("base_color_texture");
            diagnostic("PBRT omitted incomplete coverage for " + material->name + ".");
        } else if (!coverage.binding.image && !surface->base_color_texture.image) {
            surface->opacity = bounded(coverage.factor.x, 0, 1, "shape alpha");
            surface->alpha_blend = surface->opacity < 1;
        } else {
            std::array const inputs{Texture{.factor = surface->base_color, .binding = surface->base_color_texture}, coverage};
            bool             partial = false;
            auto const       packed = bake_texture(
                material->name + " coverage", "shape:" + key + ":base-color-alpha", inputs,
                [](std::span<Point const> values) { return values[0]; }, false, false,
                [&](std::span<Point const> values) {
                    float const value = bounded(values[1].x, 0, 1, "shape alpha");
                    partial |= value < 1;
                    return value;
                });
            surface->base_color = packed.factor;
            surface->base_color_texture = packed.binding;
            surface->opacity = 1;
            surface->alpha_blend = partial;
            diagnostic(
                "PBRT shape alpha is packed with base color in a native RGBA coverage map; RGB-image alpha does not alter the source's separate shape coverage.");
        }
        // Shape coverage does not belong to a shared named material. Give each
        // authored alpha scope its own durable import key, including constants.
        material_key += ":alpha:" + key;
    }
    std::string const name = type == "plymesh" ? path_text(relative(string(p, "filename")).stem()) : material->name + " " + type;
    geometry->source_mesh_name = name;
    geometry->source_name_unique = false;
    std::size_t const primitive = result_.meshes.size(), source = result_.mesh_sources.size();
    if (!curve_batch_) {
        staging_.stage(*geometry);
    }
    result_.meshes.push_back(std::move(geometry));
    for (auto const& property : missing) {
        diagnostic("PBRT material " + material->name + " lacks an image for " + property + ".");
    }
    result_.material_sources.push_back(
        {.name = material->name, .key = std::move(material_key), .surface = std::move(surface), .missing_bindings = std::move(missing)});
    result_.mesh_sources.push_back({name, key, {primitive}});
    instance({source, state_.transform, name});
}

void Reader::camera(std::string const& type, Parameters const& p) {
    if (type != "perspective" && type != "orthographic")
        throw std::invalid_argument("PBRT: camera '" + type + "' is unsupported.");
    ModelCameraSource camera;
    camera.name = "PBRT Camera";
    camera.key = "camera";
    auto const initial_medium = medium(state_.outside_medium);
    if (initial_medium.density) {
        throw std::invalid_argument("PBRT: cameras inside a grid need an explicit entry boundary. Place the camera outside the grid.");
    }
    camera.medium_absorption = initial_medium.absorption;
    camera.medium_scattering = initial_medium.scattering;
    camera.medium_anisotropy = initial_medium.anisotropy;
    float const aspect = scalar(p, "frameaspectratio", float(film_width_) / float(film_height_));
    if (!(aspect > 0))
        throw std::invalid_argument("PBRT camera aspect ratio must be positive.");
    camera.aspect_ratio = aspect;
    camera.near_distance_m = .01F;
    camera.projection = type == "orthographic" ? ModelCameraSource::Projection::Orthographic : ModelCameraSource::Projection::Perspective;
    float const fov = bounded(scalar(p, "fov", 90), .01F, 179.9F, "camera FOV") * pi / 180;
    camera.vertical_fov_radians = aspect >= 1 ? fov : 2 * std::atan(std::tan(fov / 2) / aspect);
    camera.orthographic_magnification = aspect >= 1 ? DirectX::XMFLOAT2{aspect, 1} : DirectX::XMFLOAT2{1, 1 / aspect};
    if (type == "orthographic")
        camera.far_distance_m = 1e6F;
    if (auto const* window = find(p, "screenwindow")) {
        if (window->values.size() != 4)
            throw std::invalid_argument("PBRT camera screenwindow needs four bounds.");
        float const x0 = number(window->values[0]), x1 = number(window->values[1]), y0 = number(window->values[2]),
                    y1 = number(window->values[3]);
        if (x0 != -x1 || y0 != -y1 || x1 <= 0 || y1 <= 0)
            throw std::invalid_argument("PBRT asymmetric screenwindows need an off-axis native camera.");
        if (type == "orthographic")
            camera.orthographic_magnification = {x1, y1};
        else
            camera.vertical_fov_radians = 2 * std::atan(std::tan(fov / 2) * y1);
        camera.aspect_ratio = x1 / y1;
    }
    if (scalar(p, "lensradius", 0) != 0)
        diagnostic("PBRT lens aperture is retained as a pinhole camera; depth of field is not imported.");
    auto const index = result_.cameras.size();
    result_.cameras.push_back(std::move(camera));
    auto const pose = inverse(state_.transform);
    coordinates_["camera"] = pose;
    result_.nodes.push_back({.name = "PBRT Camera", .parent = {}, .mesh = {}, .transform = pose, .camera = index});
}

void Reader::light(std::string const& type, Parameters const& p) {
    float const factor = bounded(scalar(p, "scale", 1), 0, std::numeric_limits<float>::max(), "light scale");
    if (type == "infinite") {
        core::LinearImage image;
        auto const        filename = string(p, "filename");
        if (filename.empty()) {
            auto const value = color(p, "L", {1, 1, 1}, pbrt_spectrum::Use::Radiance);
            image = {1, 1, {value.x, value.y, value.z, 1}};
        } else {
            auto const file = relative(filename);
            auto       data = bytes(file, true);
            image = platform::decode_hdr_image(data.bytes());
            bool negative = false;
            for (std::size_t offset = 0; offset < image.pixels.size(); offset += 4)
                for (unsigned c = 0; c < 3; ++c) {
                    negative |= image.pixels[offset + c] < 0;
                    image.pixels[offset + c] = std::max(0.F, image.pixels[offset + c]);
                }
            if (negative)
                diagnostic("Negative environment RGB samples were clamped to zero radiance after source color conversion.");
            // PBRT-v4 uses Clarberg's equal-area square. Resample to the native
            // equirectangular map by evaluating the analytic inverse mapping.
            unsigned const    width = std::clamp(image.width * 2U, 32U, 4096U), height = width / 2U;
            core::LinearImage converted{width, height, std::vector<float>(std::size_t(width) * height * 4U)};
            for (unsigned y = 0; y < height; ++y)
                for (unsigned x = 0; x < width; ++x) {
                    float const theta = pi * (float(y) + .5F) / float(height), longitude = 2 * pi * ((float(x) + .5F) / float(width) - .5F);
                    Point const d{std::sin(theta) * std::sin(longitude), std::cos(theta), -std::sin(theta) * std::cos(longitude)};
                    float const radius = std::sqrt(std::max(0.F, 1 - std::abs(d.z)));
                    float const angle = std::atan2(std::abs(d.y), std::abs(d.x)) * 2 / pi;
                    float       a = radius * (1 - angle), b = radius * angle;
                    if (d.z < 0) {
                        float const previous = a;
                        a = 1 - b;
                        b = 1 - previous;
                    }
                    float const u = .5F * (std::copysign(a, d.x) + 1), v = .5F * (std::copysign(b, d.y) + 1);
                    float const px = u * float(image.width) - .5F, py = v * float(image.height) - .5F;
                    int const   ix = static_cast<int>(std::floor(px)), iy = static_cast<int>(std::floor(py));
                    float const tx = px - float(ix), ty = py - float(iy);
                    auto const  sample = [&](int sx, int sy, unsigned c) {
                        sx = std::clamp(sx, 0, static_cast<int>(image.width) - 1);
                        sy = std::clamp(sy, 0, static_cast<int>(image.height) - 1);
                        return image.pixels[(std::size_t(sy) * image.width + static_cast<unsigned>(sx)) * 4U + c];
                    };
                    auto const at = (std::size_t(y) * width + x) * 4U;
                    for (unsigned c = 0; c < 3; ++c)
                        converted.pixels[at + c] = std::lerp(std::lerp(sample(ix, iy, c), sample(ix + 1, iy, c), tx),
                                                             std::lerp(sample(ix, iy + 1, c), sample(ix + 1, iy + 1, c), tx), ty);
                    converted.pixels[at + 3] = 1;
                }
            image = std::move(converted);
            diagnostic(
                "PBRT-v4 infinite maps are resampled from equal-area square to native equirectangular RGBE environments (up to 4096x2048).");
        }
        if (find(p, "illuminance")) {
            double sum = 0, weights = 0;
            for (unsigned y = 0; y < image.height; ++y) {
                double const weight = std::sin(pi * (double(y) + .5) / image.height);
                for (unsigned x = 0; x < image.width; ++x) {
                    auto const at = (std::size_t(y) * image.width + x) * 4U;
                    sum += (.2126 * image.pixels[at] + .7152 * image.pixels[at + 1] + .0722 * image.pixels[at + 2]) * weight;
                    weights += weight;
                }
            }
            double const average = sum / weights;
            if (!(average > 0))
                throw std::invalid_argument("PBRT cannot normalize a black environment to illuminance.");
            float const multiplier = bounded(scalar(p, "illuminance", 1), 0, std::numeric_limits<float>::max(), "environment illuminance") /
                                     static_cast<float>(average * pi);
            for (std::size_t i = 0; i < image.pixels.size(); i += 4)
                for (unsigned c = 0; c < 3; ++c)
                    image.pixels[i + c] *= multiplier;
        }
        auto const index = result_.environments.size();
        auto       payload = std::make_shared<ImageAsset const>(ImageAsset{platform::encode_radiance_hdr(image)});
        result_.environments.push_back({.name = "PBRT Environment",
                                        .key = "index:" + std::to_string(index),
                                        .image = std::move(payload),
                                        .strength = factor,
                                        .transform = state_.transform});
        result_.nodes.push_back({.name = "PBRT Environment", .parent = {}, .mesh = {}, .transform = identity(), .environment = index});
        if (find(p, "portal"))
            diagnostic("PBRT environment portals affect sampling only; the native renderer uses its environment importance sampler.");
        return;
    }
    if (type != "point" && type != "spot" && type != "distant")
        throw std::invalid_argument("PBRT: light '" + type + "' requires a native photometric/projection light implementation.");
    ModelLightSource light;
    light.name = "PBRT " + type;
    light.key = "index:" + std::to_string(result_.lights.size());
    light.kind = type == "point"  ? ModelLightSource::Kind::Point
                 : type == "spot" ? ModelLightSource::Kind::Spot
                                  : ModelLightSource::Kind::Directional;
    light.color = color(p, type == "distant" ? "L" : "I", {1, 1, 1}, pbrt_spectrum::Use::Radiance);
    light.intensity = factor;
    Point const from = point(p, "from", {}), to = point(p, "to", {0, 0, 1});
    auto const  pose = multiply(frame(from, subtract(to, from)), state_.transform);
    if (type == "spot") {
        float const cone = bounded(scalar(p, "coneangle", 30), 0, 89.9F, "spot cone");
        float const delta = bounded(scalar(p, "conedeltaangle", 5), 0, cone, "spot falloff");
        light.outer_cone_radians = cone * pi / 180;
        light.inner_cone_radians = (cone - delta) * pi / 180;
    }
    auto const power_name = type == "distant" ? "illuminance" : "power";
    if (find(p, power_name)) {
        float const luminance = .2126F * light.color.x + .7152F * light.color.y + .0722F * light.color.z;
        if (!(luminance > 0))
            throw std::invalid_argument("PBRT cannot normalize a black light to luminous power.");
        float const angle = type == "point" ? 4 * pi
                            : type == "spot"
                                ? 2 * pi * (1 - .5F * (std::cos(light.inner_cone_radians) + std::cos(light.outer_cone_radians)))
                                : 1;
        light.intensity *= bounded(scalar(p, power_name, 1), 0, std::numeric_limits<float>::max(), "light power") / (luminance * angle);
        if (type == "spot")
            diagnostic("PBRT spotlight power uses the native cone falloff; its transition profile differs from PBRT's quartic falloff.");
    }
    auto const index = result_.lights.size();
    result_.lights.push_back(std::move(light));
    result_.nodes.push_back({.name = "PBRT " + type, .parent = {}, .mesh = {}, .transform = pose, .light = index});
}

void Reader::parse(Path const& file) {
    auto const canonical = std::filesystem::weakly_canonical(path_.parent_path() / file);
    if (active_files_.size() >= 64 || !active_files_.insert(canonical).second)
        throw std::invalid_argument("PBRT: Include/Import recursion or nesting limit reached.");
    if (file.extension() == ".gz")
        throw std::invalid_argument("PBRT: decompress .pbrt.gz sources before import.");
    auto const  data = bytes(file);
    Lexer       lexer(data.bytes(), file);
    auto const  occurrence = ++curve_file_occurrences_[file];
    auto const  file_key = path_text(file);
    std::size_t curve_line = 0, curve_on_line = 0;
    while (!lexer.done()) {
        auto const command = lexer.take();
        if (command.quoted)
            lexer.fail("expected a directive, found a quoted string");
        auto const& op = command.text;
        // Only consecutive shapes share a batch. Parsing boundaries and every
        // non-Shape directive can alter local shape state or source identity.
        if (op != "Shape") {
            finish_curve_batch();
        }
        auto const num = [&] { return number(lexer.take()); };
        auto const vec = [&] {
            float const x = num(), y = num(), z = num();
            return Point{x, y, z};
        };
        auto const push = [&](char kind) {
            if (states_.size() >= 1024)
                lexer.fail("attribute nesting limit reached");
            states_.push_back(state_);
            scopes_.push_back(kind);
        };
        auto const pop = [&](char kind) {
            if (scopes_.empty() || scopes_.back() != kind)
                lexer.fail("mismatched attribute/object/transform scope");
            if (kind == 't')
                state_.transform = states_.back().transform;
            else
                state_ = states_.back();
            states_.pop_back();
            scopes_.pop_back();
        };
        if (op == "Include" || op == "Import") {
            auto const include = relative(string(lexer));
            if (op == "Include")
                parse(include);
            else {
                // Imports inherit the caller state but keep their new named
                // definitions private, as in PBRT-v4's parallel parsing model.
                auto       saved_textures = textures_;
                auto       saved_materials = materials_;
                auto       saved_media = media_;
                auto       saved_objects = objects_;
                auto const saved_state = state_;
                auto const depth = states_.size();
                parse(include);
                if (states_.size() != depth || object_)
                    lexer.fail("Import must leave its scopes balanced");
                textures_ = std::move(saved_textures);
                materials_ = std::move(saved_materials);
                media_ = std::move(saved_media);
                objects_ = std::move(saved_objects);
                state_ = saved_state;
            }
        } else if (op == "WorldBegin") {
            if (world_ || !states_.empty())
                lexer.fail("duplicate or nested WorldBegin");
            world_ = true;
            state_.transform = identity();
            coordinates_["world"] = state_.transform;
        } else if (op == "WorldEnd") {
            if (!world_ || !states_.empty())
                lexer.fail("unbalanced WorldEnd");
            diagnostic("PBRT legacy WorldEnd is accepted; v4 scenes end at end of file.");
        } else if (op == "Identity") {
            state_.transform = identity();
        } else if (op == "Translate" || op == "Scale") {
            auto const value = vec();
            auto       matrix = identity();
            if (op == "Translate") {
                matrix.m[3][0] = value.x;
                matrix.m[3][1] = value.y;
                matrix.m[3][2] = value.z;
            } else {
                if (value.x == 0 || value.y == 0 || value.z == 0)
                    lexer.fail("zero scale produces a singular transform");
                matrix.m[0][0] = value.x;
                matrix.m[1][1] = value.y;
                matrix.m[2][2] = value.z;
            }
            state_.transform = multiply(matrix, state_.transform);
        } else if (op == "Rotate") {
            float const  angle = num() * pi / 180;
            auto const   axis = normalized(vec());
            float const  c = std::cos(angle), s = std::sin(angle), t = 1 - c;
            Matrix const matrix{t * axis.x * axis.x + c,
                                t * axis.x * axis.y + s * axis.z,
                                t * axis.x * axis.z - s * axis.y,
                                0,
                                t * axis.x * axis.y - s * axis.z,
                                t * axis.y * axis.y + c,
                                t * axis.y * axis.z + s * axis.x,
                                0,
                                t * axis.x * axis.z + s * axis.y,
                                t * axis.y * axis.z - s * axis.x,
                                t * axis.z * axis.z + c,
                                0,
                                0,
                                0,
                                0,
                                1};
            state_.transform = multiply(matrix, state_.transform);
        } else if (op == "LookAt") {
            auto const eye = vec(), target = vec(), up = vec();
            state_.transform = multiply(inverse(frame(eye, subtract(target, eye), up)), state_.transform);
        } else if (op == "Transform" || op == "ConcatTransform") {
            bool const bracket = !lexer.peek().quoted && lexer.peek().text == "[";
            if (bracket)
                lexer.take();
            Matrix matrix{};
            // PBRT's textual matrix is column-major; DirectX uses row vectors.
            // Its 16 consecutive values therefore already form our row matrix.
            for (auto& row : matrix.m)
                for (auto& value : row)
                    value = num();
            if (bracket && lexer.take().text != "]")
                lexer.fail("transform needs exactly 16 numbers");
            if (matrix.m[0][3] != 0 || matrix.m[1][3] != 0 || matrix.m[2][3] != 0 || matrix.m[3][3] != 1)
                lexer.fail("non-affine shape transform");
            static_cast<void>(inverse(matrix));
            state_.transform = op == "Transform" ? matrix : multiply(matrix, state_.transform);
        } else if (op == "CoordinateSystem") {
            coordinates_[string(lexer)] = state_.transform;
        } else if (op == "CoordSysTransform") {
            auto const name = string(lexer);
            auto const found = coordinates_.find(name);
            if (found == coordinates_.end())
                lexer.fail("undefined coordinate system " + name);
            state_.transform = found->second;
        } else if (op == "TransformTimes") {
            static_cast<void>(num());
            static_cast<void>(num());
        } else if (op == "ActiveTransform") {
            if (lexer.take().text != "All")
                lexer.fail("animated transforms need native motion support; bake a static pose before import");
        } else if (op == "AttributeBegin") {
            if (!world_)
                lexer.fail("AttributeBegin must be inside WorldBegin");
            push('a');
        } else if (op == "AttributeEnd") {
            pop('a');
        } else if (op == "TransformBegin") {
            push('t');
            diagnostic("PBRT legacy transform scopes are accepted; v4 sources should use AttributeBegin/AttributeEnd.");
        } else if (op == "TransformEnd") {
            pop('t');
        } else if (op == "ObjectBegin") {
            if (!world_ || object_)
                lexer.fail("nested or out-of-world ObjectBegin");
            auto name = string(lexer);
            if (!objects_.emplace(name, std::vector<Shape>{}).second)
                lexer.fail("duplicate object name " + name);
            push('o');
            object_ = std::move(name);
        } else if (op == "ObjectEnd") {
            if (!object_)
                lexer.fail("ObjectEnd has no ObjectBegin");
            pop('o');
            object_.reset();
        } else if (op == "ObjectInstance") {
            if (!world_ || object_)
                lexer.fail("nested or out-of-world object instance");
            auto const name = string(lexer);
            auto const found = objects_.find(name);
            if (found == objects_.end())
                lexer.fail("undefined object " + name);
            auto const parent = result_.nodes.size();
            result_.nodes.push_back({.name = name, .parent = {}, .mesh = {}, .transform = state_.transform});
            for (auto const& shape : found->second) {
                result_.nodes.push_back({.name = shape.name, .parent = parent, .mesh = shape.mesh, .transform = shape.transform});
                for (auto primitive : result_.mesh_sources.at(shape.mesh).primitives) {
                    result_.instances.push_back({shape.name, primitive, multiply(shape.transform, state_.transform)});
                }
            }
        } else if (op == "ReverseOrientation") {
            state_.reversed = !state_.reversed;
        } else if (op == "Texture") {
            if (!world_)
                lexer.fail("Texture must be inside WorldBegin");
            auto const name = string(lexer), category = string(lexer), type = string(lexer);
            define_texture(name, category, type, parameters(lexer));
        } else if (op == "Material") {
            if (!world_)
                lexer.fail("Material must be inside WorldBegin");
            auto const type = string(lexer);
            auto const key = "inline:" + path_text(file) + ":index:" + std::to_string(command.line);
            state_.material = material(type, key, type, parameters(lexer));
        } else if (op == "MakeNamedMaterial") {
            if (!world_)
                lexer.fail("MakeNamedMaterial must be inside WorldBegin");
            auto const name = string(lexer);
            auto const p = parameters(lexer);
            auto const type = string(p, "type");
            if (type.empty())
                lexer.fail("named material needs string type");
            if (!materials_.emplace(name, material(name, "name:" + path_text(file) + ":" + name, type, p)).second)
                lexer.fail("duplicate material name " + name);
        } else if (op == "NamedMaterial") {
            auto const name = string(lexer);
            auto const found = materials_.find(name);
            if (found == materials_.end())
                lexer.fail("undefined material " + name);
            state_.material = found->second;
        } else if (op == "Shape") {
            if (!world_)
                lexer.fail("Shape must be inside WorldBegin");
            auto const type = string(lexer);
            auto const p = parameters(lexer);
            if (type == "curve") {
                if (curve_line != command.line) {
                    curve_line = command.line;
                    curve_on_line = 0;
                }
                auto const key = file_key + ":curve:index:" + std::to_string(command.line) + ":" + std::to_string(++curve_on_line) +
                                 ":include:" + std::to_string(occurrence);
                shape(type, p, key);
                continue;
            }
            auto const key = type == "plymesh" ? "path:" + path_text(relative(string(p, "filename"))) +
                                                     ":material:" + state_.material->key + (state_.reversed ? ":reversed" : "") +
                                                     (state_.emitter ? ":emitter:index:" + std::to_string(command.line) : "")
                                               : path_text(file) + ":shape:index:" + std::to_string(command.line);
            shape(type, p, key);
        } else if (op == "AreaLightSource") {
            auto const type = string(lexer);
            auto const p = parameters(lexer);
            if (type != "diffuse")
                lexer.fail("only diffuse area emission is supported");
            state_.emitter = true;
            state_.emission = scale(color(p, "L", {1, 1, 1}, pbrt_spectrum::Use::Radiance),
                                    bounded(scalar(p, "scale", 1), 0, std::numeric_limits<float>::max(), "emission scale"));
            state_.two_sided = boolean(p, "twosided", false);
            state_.emission_texture = {};
            state_.missing_emission = false;
            if (find(p, "filename")) {
                auto const emission = image_texture(relative(string(p, "filename")), false);
                state_.emission_texture = emission.binding;
                state_.missing_emission = emission.missing;
            }
            if (find(p, "power"))
                lexer.fail("area-light luminous power requires source surface integration; provide emitted radiance L instead");
        } else if (op == "LightSource") {
            if (!world_ || object_)
                lexer.fail("lights must be outside object definitions and inside WorldBegin");
            auto const type = string(lexer);
            light(type, parameters(lexer));
        } else if (op == "Camera") {
            if (world_)
                lexer.fail("Camera must precede WorldBegin");
            auto const type = string(lexer);
            camera(type, parameters(lexer));
        } else if (op == "Film") {
            if (world_)
                lexer.fail("Film must precede WorldBegin");
            static_cast<void>(string(lexer));
            auto const p = parameters(lexer);
            auto const width = bounded(scalar(p, "xresolution", 1280), 1, 65536, "film width");
            auto const height = bounded(scalar(p, "yresolution", 720), 1, 65536, "film height");
            if (std::floor(width) != width || std::floor(height) != height)
                lexer.fail("film dimensions must be integers");
            film_width_ = static_cast<unsigned>(width);
            film_height_ = static_cast<unsigned>(height);
            diagnostic(
                "PBRT film output/exposure and integrator/sampler/filter settings are not applied to the project; configure native Project Settings separately.");
        } else if (op == "Integrator" || op == "Sampler" || op == "PixelFilter" || op == "Accelerator") {
            if (world_)
                lexer.fail("rendering options must precede WorldBegin");
            static_cast<void>(string(lexer));
            static_cast<void>(parameters(lexer));
            diagnostic(
                "PBRT film output/exposure and integrator/sampler/filter settings are not applied to the project; configure native Project Settings separately.");
        } else if (op == "Option") {
            static_cast<void>(parameters(lexer));
            diagnostic("PBRT global rendering options are not imported into native Project Settings.");
        } else if (op == "ColorSpace") {
            if (string(lexer) != "srgb")
                lexer.fail("wide-gamut PBRT RGB values require conversion to native linear sRGB");
        } else if (op == "MakeNamedMedium") {
            auto const name = string(lexer);
            define_medium(name, path_text(file) + ":" + name, parameters(lexer));
        } else if (op == "MediumInterface") {
            state_.inside_medium = string(lexer, true);
            state_.outside_medium = !lexer.done() && lexer.peek().quoted ? string(lexer, true) : state_.inside_medium;
        } else {
            lexer.fail("unsupported directive " + op);
        }
    }
    finish_curve_batch();
    active_files_.erase(canonical);
}

ModelSource Reader::read(bool) {
    parse(path_.filename());
    if (!world_)
        throw std::invalid_argument("PBRT scene has no WorldBegin.");
    if (!states_.empty() || object_)
        throw std::invalid_argument("PBRT scene ends with an unclosed attribute/object scope.");
    if (result_.nodes.empty())
        throw std::invalid_argument("PBRT scene contains no imported shapes, cameras, or lights.");
    if (curve_count_ != 0) {
        diagnostic("PBRT: tessellated " + std::to_string(curve_count_) + " cylindrical curves into " + std::to_string(curve_mesh_count_) +
                   " native meshes (" + std::to_string(curve_bytes_) +
                   " vertex and index bytes). Open tubes use adaptive centerline samples, four or eight sides and strand tangents.");
        if (curve_loose_spans_ || curve_capped_spans_)
            diagnostic("PBRT found " + std::to_string(curve_loose_spans_) +
                       " curve span(s) with a centerline deviation bound above the maximum strand diameter. The largest bound was " +
                       std::to_string(curve_max_width_ratio_) + " diameters. The subdivision limit prevented further refinement of " +
                       std::to_string(curve_capped_spans_) +
                       " span(s) above tolerance. These bounds may overestimate the actual deviation.");
    }
    diagnostic(
        "PBRT is imported as native RGB scene assets. Spectral equivalence and PBRT integrator/sampling equivalence are not implied.");
    return std::move(result_);
}

} // namespace

ModelSource load_pbrt(Path const& path, ModelSourceFile const& observe, bool include_unused_images, ModelImportOptions options) {
    TAJS_PROFILE_SCOPE_CATEGORY("Asset.Import.PBRT", tajs::diagnostics::Category::Asset);
    return Reader(std::filesystem::weakly_canonical(std::filesystem::absolute(path)), observe, options).read(include_unused_images);
}
} // namespace tajs::assets
