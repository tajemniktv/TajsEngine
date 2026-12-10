#include "engine/platform/exr_image.h"
#include "engine/platform/atomic_file.h"

#include <exr.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <ostream>
#include <stdexcept>
#include <string>
#include <string_view>

namespace tajs::platform {
namespace {
constexpr std::size_t decode_budget = 768ULL * 1024ULL * 1024ULL;
constexpr std::size_t maximum_pixels = 32ULL * 1024ULL * 1024ULL;

void check(exr_result result, char const* operation) {
    if (result != EXR_SUCCESS) {
        throw std::invalid_argument(std::string("EXR ") + operation + ": " + exr_result_string(result));
    }
}

// A cumulative allocation limit covers codec scratch and output simultaneously,
// in addition to TinyEXR's separate header/pixel limits. No exception crosses C.
struct Budget {
    struct alignas(std::max_align_t) Block {
        std::size_t bytes;
    };
    std::size_t used = 0;
    static void* allocate(void* user, std::size_t bytes) noexcept {
        auto& budget = *static_cast<Budget*>(user);
        if (bytes > decode_budget - budget.used || bytes > decode_budget - sizeof(Block))
            return nullptr;
        auto* block = static_cast<Block*>(std::malloc(sizeof(Block) + bytes));
        if (!block)
            return nullptr;
        block->bytes = bytes;
        budget.used += bytes;
        return block + 1;
    }
    static void release(void* user, void* pointer) noexcept {
        if (!pointer)
            return;
        auto* block = static_cast<Block*>(pointer) - 1;
        static_cast<Budget*>(user)->used -= block->bytes;
        std::free(block);
    }
};

ImageExtent extent(exr_box2i const& window) {
    auto const width = std::int64_t(window.max_x) - window.min_x + 1;
    auto const height = std::int64_t(window.max_y) - window.min_y + 1;
    if (width <= 0 || height <= 0 || width > 16384 || height > 16384 || std::uint64_t(width) * std::uint64_t(height) > maximum_pixels) {
        throw std::invalid_argument("EXR image windows must fit within 16384 pixels per edge and 32 megapixels.");
    }
    return {static_cast<unsigned>(width), static_cast<unsigned>(height)};
}

struct Channels {
    std::array<int, 4> indices{-1, -1, -1, -1};
    bool               luminance = false;
    bool               chroma = false;
};

Channels channels(exr_header const& header) {
    if (header.num_channels <= 0 || header.num_channels > 64 || !header.channels) {
        throw std::invalid_argument("EXR needs between 1 and 64 channels.");
    }
    auto const index = [&](std::string const& name) {
        for (int c = 0; c < header.num_channels; ++c)
            if (name == header.channels[c].name)
                return c;
        return -1;
    };
    auto const group = [&](std::string const& prefix) {
        Channels result{{index(prefix + "R"), index(prefix + "G"), index(prefix + "B"), index(prefix + "A")}};
        if (result.indices[0] < 0 || result.indices[1] < 0 || result.indices[2] < 0) {
            result.indices = {index(prefix + "Y"), index(prefix + "RY"), index(prefix + "BY"), index(prefix + "A")};
            result.luminance = result.indices[0] >= 0;
            result.chroma = result.luminance && result.indices[1] >= 0 && result.indices[2] >= 0;
            if (!result.chroma)
                result.indices[1] = result.indices[2] = result.indices[0];
        }
        return result;
    };
    auto selected = group("");
    if (selected.indices[0] >= 0)
        return selected;
    bool found = false;
    for (int c = 0; c < header.num_channels; ++c) {
        std::string_view const name(header.channels[c].name);
        if (!name.ends_with(".R") && !name.ends_with(".Y"))
            continue;
        auto const candidate = group(std::string(name.substr(0, name.size() - 1)));
        if (candidate.indices[0] < 0)
            continue;
        if (found)
            throw std::invalid_argument("EXR contains several color layers; export the intended RGB or Y layer.");
        selected = candidate;
        found = true;
    }
    if (!found)
        throw std::invalid_argument("EXR needs RGB(A), Y(A), or Y/RY/BY color channels.");
    return selected;
}

class Reader {
public:
    explicit Reader(std::span<std::uint8_t const> bytes) {
        exr_context* context = nullptr;
        check(exr_context_create(&allocator, &context), "context");
        context_.reset(context);
        check(exr_context_set_max_image_bytes(context, 512ULL * 1024ULL * 1024ULL), "pixel limit");
        check(exr_context_set_max_file_bytes(context, 512ULL * 1024ULL * 1024ULL), "file limit");
        check(exr_context_set_max_header_bytes(context, 16ULL * 1024ULL * 1024ULL), "header limit");
        exr_reader* reader = nullptr;
        check(exr_reader_open_memory_ctx(context, bytes.data(), bytes.size(), &allocator, &reader), "open");
        reader_.reset(reader);
        check(exr_reader_parse_header(reader), "header");
        if (exr_reader_num_parts(reader) != 1) {
            throw std::invalid_argument("EXR contains multiple parts; export the intended flat image part.");
        }
        header = exr_reader_part_header(reader, 0);
        if (!header || header->part_type == EXR_PART_DEEP_SCANLINE || header->part_type == EXR_PART_DEEP_TILED) {
            throw std::invalid_argument("Deep EXR images must be flattened before texture import.");
        }
        static_cast<void>(extent(header->data_window));
        display_extent = extent(header->display_window);
        selected = channels(*header);
        if (header->compression == EXR_COMPRESSION_DWAA || header->compression == EXR_COMPRESSION_DWAB) {
            throw std::invalid_argument("EXR DWAA/DWAB compression is unsupported; save with ZIP, PIZ, or another supported codec.");
        }
    }
    void read(exr_part& part) { check(exr_reader_read_part(reader_.get(), 0, &part), "pixels"); }
    Budget            budget;
    exr_allocator     allocator{&budget, &Budget::allocate, &Budget::release};
    exr_header const* header = nullptr;
    ImageExtent       display_extent;
    Channels          selected;

private:
    std::unique_ptr<exr_context, decltype(&exr_context_destroy)> context_{nullptr, exr_context_destroy};
    std::unique_ptr<exr_reader, decltype(&exr_reader_close)>     reader_{nullptr, exr_reader_close};
};

using Matrix = std::array<std::array<double, 3>, 3>;
using Vector = std::array<double, 3>;
Vector multiply(Matrix const& m, Vector const& v) {
    Vector r{};
    for (unsigned row = 0; row < 3; ++row)
        for (unsigned c = 0; c < 3; ++c)
            r[row] += m[row][c] * v[c];
    return r;
}
Matrix multiply(Matrix const& a, Matrix const& b) {
    Matrix r{};
    for (unsigned row = 0; row < 3; ++row)
        for (unsigned c = 0; c < 3; ++c)
            for (unsigned k = 0; k < 3; ++k)
                r[row][c] += a[row][k] * b[k][c];
    return r;
}
Matrix inverse(Matrix const& a) {
    Matrix r{};
    for (unsigned row = 0; row < 3; ++row)
        for (unsigned c = 0; c < 3; ++c) {
            r[c][row] = a[(row + 1) % 3][(c + 1) % 3] * a[(row + 2) % 3][(c + 2) % 3] -
                        a[(row + 1) % 3][(c + 2) % 3] * a[(row + 2) % 3][(c + 1) % 3];
        }
    double const determinant = a[0][0] * r[0][0] + a[0][1] * r[1][0] + a[0][2] * r[2][0];
    if (!std::isfinite(determinant) || std::abs(determinant) < 1e-12)
        throw std::invalid_argument("EXR chromaticities are degenerate.");
    for (auto& row : r)
        for (auto& value : row)
            value /= determinant;
    return r;
}
Vector xyz(double x, double y) {
    if (!std::isfinite(x) || !std::isfinite(y) || std::abs(y) < 1e-12)
        throw std::invalid_argument("EXR chromaticities are invalid.");
    return {x / y, 1, (1 - x - y) / y};
}
Matrix color_matrix(exr_header const& header) {
    Matrix const identity{{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}};
    if (!header.has_chromaticities)
        return identity;
    Matrix primaries{};
    for (unsigned c = 0; c < 3; ++c) {
        auto const column = xyz(header.chromaticities[c * 2], header.chromaticities[c * 2 + 1]);
        for (unsigned row = 0; row < 3; ++row)
            primaries[row][c] = column[row];
    }
    auto const white = xyz(header.chromaticities[6], header.chromaticities[7]);
    auto const scale = multiply(inverse(primaries), white);
    for (unsigned row = 0; row < 3; ++row)
        for (unsigned c = 0; c < 3; ++c)
            primaries[row][c] *= scale[c];
    Matrix const bradford{{{.8951, .2664, -.1614}, {-.7502, 1.7135, .0367}, {.0389, -.0685, 1.0296}}};
    auto const   source_cone = multiply(bradford, white);
    auto const   target_cone = multiply(bradford, xyz(.3127, .3290));
    Matrix       adapt{};
    for (unsigned c = 0; c < 3; ++c) {
        if (!std::isfinite(source_cone[c]) || std::abs(source_cone[c]) < 1e-12)
            throw std::invalid_argument("EXR whitepoint is invalid.");
        adapt[c][c] = target_cone[c] / source_cone[c];
    }
    Matrix const xyz_to_rec709{{{3.2409699419, -1.5373831776, -.4986107603},
                                {-.9692436363, 1.8759675015, .0415550574},
                                {.0556300797, -.2039769589, 1.0569715142}}};
    return multiply(xyz_to_rec709, multiply(inverse(bradford), multiply(adapt, multiply(bradford, primaries))));
}
} // namespace

bool is_exr_image(std::span<std::uint8_t const> encoded) noexcept {
    return encoded.size() >= 4 && encoded[0] == 0x76 && encoded[1] == 0x2f && encoded[2] == 0x31 && encoded[3] == 0x01;
}

ImageExtent exr_image_dimensions(std::span<std::uint8_t const> encoded) { return Reader(encoded).display_extent; }

core::LinearImage decode_exr_image(std::span<std::uint8_t const> encoded, bool const convert_chromaticities) {
    Reader reader(encoded);
    struct Part {
        exr_part             value{};
        exr_allocator const* allocator;
        ~Part() { exr_part_free(allocator, &value); }
    } part{{}, &reader.allocator};
    reader.read(part.value);
    // Select only the color channels, leaving unrelated AOV channels in the
    // decoded part. TinyEXR expands channel subsampling in absolute coordinates.
    std::array<exr_channel, 4> selected_channels{};
    std::array<void*, 4>       planes{};
    unsigned const             count = reader.selected.indices[3] >= 0 ? 4U : 3U;
    char const* const          rgb[] = {"R", "G", "B", "A"};
    char const* const          yc[] = {"Y", "RY", "BY", "A"};
    for (unsigned c = 0; c < count; ++c) {
        auto const index = reader.selected.indices[c];
        selected_channels[c] = part.value.header.channels[index];
        auto const* name = reader.selected.chroma ? yc[c] : rgb[c];
        std::copy_n(name, std::strlen(name) + 1U, selected_channels[c].name);
        planes[c] = part.value.images[index];
    }
    exr_part view = part.value;
    view.header.num_channels = static_cast<int>(count);
    view.header.channels = selected_channels.data();
    view.images = planes.data();
    struct Pixels {
        float*  value = nullptr;
        Budget* budget;
        ~Pixels() { Budget::release(budget, value); }
    } pixels{nullptr, &reader.budget};
    int width = 0, height = 0, components = 0;
    if (reader.selected.chroma) {
        check(exr_part_yc_to_rgba_float(&reader.allocator, &view, &pixels.value, &width, &height), "chroma reconstruction");
        components = 4;
    } else {
        check(exr_part_to_rgba_float(&reader.allocator, &view, &pixels.value, &width, &height, &components), "channel conversion");
    }
    Matrix const      identity{{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}};
    auto const        transform = convert_chromaticities ? color_matrix(*reader.header) : identity;
    core::LinearImage result{reader.display_extent.width, reader.display_extent.height,
                             std::vector<float>(std::size_t(reader.display_extent.width) * reader.display_extent.height * 4U)};
    auto const&       data = reader.header->data_window;
    auto const&       display = reader.header->display_window;
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x) {
            auto const  sx = std::int64_t(data.min_x) + x - display.min_x;
            auto const  sy = std::int64_t(data.min_y) + y - display.min_y;
            auto const* sample = pixels.value + (std::size_t(y) * static_cast<unsigned>(width) + static_cast<unsigned>(x)) *
                                                    static_cast<unsigned>(components);
            auto const  color = multiply(transform, Vector{sample[0], sample[1], sample[2]});
            float const alpha = components == 4 ? sample[3] : 1.F;
            if (!std::ranges::all_of(color, [](double v) { return std::isfinite(v) && std::abs(v) <= 3.402823466e38; }) ||
                !std::isfinite(alpha)) {
                throw std::invalid_argument("EXR color and alpha samples must be finite.");
            }
            if (sx < 0 || sy < 0 || sx >= result.width || sy >= result.height)
                continue;
            auto const at = (std::size_t(sy) * result.width + std::size_t(sx)) * 4U;
            for (unsigned c = 0; c < 3; ++c)
                result.pixels[at + c] = static_cast<float>(color[c]);
            result.pixels[at + 3] = alpha;
        }
    return result;
}
void write_scalar_exr(std::filesystem::path const& path, ImageExtent size, std::span<float const> samples) {
    auto const count = static_cast<std::uint64_t>(size.width) * size.height;
    if (!count || size.width > 16384U || size.height > 16384U || count > maximum_pixels || count != samples.size() ||
        !std::ranges::all_of(samples, [](float sample) { return std::isfinite(sample); })) {
        throw std::invalid_argument("EXR output needs a complete, finite scalar image within 32 megapixels.");
    }

    exr_writer* handle = nullptr;
    check(exr_writer_create(nullptr, &handle), "create writer");
    std::unique_ptr<exr_writer, decltype(&exr_writer_destroy)> writer(handle, exr_writer_destroy);
    auto const       window = exr_box2i{0, 0, static_cast<int>(size.width) - 1, static_cast<int>(size.height) - 1};
    exr_channel      channel{.name = "Y", .pixel_type = EXR_PIXEL_FLOAT, .x_sampling = 1, .y_sampling = 1};
    exr_header const header{.part_type = EXR_PART_SCANLINE,
                            .compression = EXR_COMPRESSION_ZIP,
                            .line_order = EXR_LINEORDER_INCREASING_Y,
                            .data_window = window,
                            .display_window = window,
                            .pixel_aspect_ratio = 1.F,
                            .screen_window_width = 1.F,
                            .num_channels = 1,
                            .channels = &channel};
    check(exr_writer_add_part(writer.get(), &header, nullptr), "define scalar image");
    check(exr_writer_set_channel(writer.get(), 0, "Y", samples.data()), "set image samples");
    void*       bytes = nullptr;
    std::size_t written = 0;
    check(exr_writer_finalize_to_memory(writer.get(), &bytes, &written), "encode scalar image");
    std::unique_ptr<void, decltype(&std::free)> encoded(bytes, std::free);
    write_atomic_file(
        path, [&](std::ostream& output) { output.write(static_cast<char const*>(encoded.get()), static_cast<std::streamsize>(written)); });
}
} // namespace tajs::platform
