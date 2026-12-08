#include "engine/platform/heightmap_image.h"

#include "engine/platform/hdr_image.h"
#include "engine/platform/image.h"
#include "engine/platform/wic_apartment.h"

#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <fstream>
#include <limits>
#include <stdexcept>

namespace tajs::platform {
namespace {
using Microsoft::WRL::ComPtr;

void check(HRESULT result, char const* message) {
    if (FAILED(result)) {
        throw std::runtime_error(message);
    }
}

template <class T>
core::LinearImage copy_samples(IWICBitmapSource& source, unsigned width, unsigned height, unsigned channels, double scale) {
    std::size_t const count = static_cast<std::size_t>(width) * height * channels;
    if (count > std::numeric_limits<UINT>::max() / sizeof(T)) {
        throw std::invalid_argument("This heightmap exceeds the supported decoded image size.");
    }
    std::vector<T> samples(count);
    check(source.CopyPixels(nullptr, width * channels * static_cast<unsigned>(sizeof(T)), static_cast<UINT>(samples.size() * sizeof(T)),
                            reinterpret_cast<BYTE*>(samples.data())),
          "Could not read heightmap samples.");
    core::LinearImage result{.width = width, .height = height, .pixels = std::vector<float>(static_cast<std::size_t>(width) * height * 4U)};
    for (std::size_t pixel = 0U; pixel < static_cast<std::size_t>(width) * height; ++pixel) {
        for (unsigned channel = 0U; channel < 3U; ++channel) {
            result.pixels[pixel * 4U + channel] = static_cast<float>(samples[pixel * channels + (channels == 1U ? 0U : channel)] * scale);
        }
        result.pixels[pixel * 4U + 3U] = 1.0F;
    }
    return result;
}
} // namespace

core::LinearImage decode_heightmap_image(std::span<std::uint8_t const> encoded) {
    if (is_hdr_image(encoded))
        return decode_hdr_image(encoded, false);
    if (encoded.empty() || encoded.size() > std::numeric_limits<DWORD>::max()) {
        throw std::invalid_argument("The heightmap source is empty or too large.");
    }
    WicApartment const         apartment{"Could not initialize COM for heightmap decoding."};
    ComPtr<IWICImagingFactory> factory;
    check(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory)),
          "Could not open Windows Imaging Component for the heightmap.");
    auto               backing = std::vector<std::uint8_t>(encoded.begin(), encoded.end());
    ComPtr<IWICStream> stream;
    check(factory->CreateStream(&stream), "Could not create a heightmap stream.");
    check(stream->InitializeFromMemory(backing.data(), static_cast<DWORD>(backing.size())), "Could not open the heightmap stream.");
    ComPtr<IWICBitmapDecoder> decoder;
    if (FAILED(factory->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnDemand, &decoder))) {
        // The engine's non-WIC texture codecs provide the same RGBA contract.
        auto const        image = decode_texture_image(encoded);
        core::LinearImage result{.width = image.width, .height = image.height, .pixels = {}};
        result.pixels.reserve(image.pixels.size());
        for (auto sample : image.pixels) {
            result.pixels.push_back(static_cast<float>(sample) / 255.0F);
        }
        return result;
    }
    ComPtr<IWICBitmapFrameDecode> frame;
    check(decoder->GetFrame(0U, &frame), "The heightmap image has no decodable frame.");
    unsigned width = 0U, height = 0U;
    check(frame->GetSize(&width, &height), "Could not read heightmap dimensions.");
    if (width == 0U || height == 0U || width > 16384U || height > 16384U) {
        throw std::invalid_argument("Heightmap dimensions must be between 1 and 16384 pixels.");
    }
    WICPixelFormatGUID format{};
    check(frame->GetPixelFormat(&format), "Could not read the heightmap pixel format.");
    if (format == GUID_WICPixelFormat16bppGray) {
        return copy_samples<std::uint16_t>(*frame.Get(), width, height, 1U, 1.0 / 65535.0);
    }
    if (format == GUID_WICPixelFormat48bppRGB || format == GUID_WICPixelFormat64bppRGBA) {
        return copy_samples<std::uint16_t>(*frame.Get(), width, height, format == GUID_WICPixelFormat48bppRGB ? 3U : 4U, 1.0 / 65535.0);
    }
    if (format == GUID_WICPixelFormat32bppGrayFloat || format == GUID_WICPixelFormat96bppRGBFloat ||
        format == GUID_WICPixelFormat128bppRGBAFloat) {
        auto const channels = format == GUID_WICPixelFormat32bppGrayFloat ? 1U : format == GUID_WICPixelFormat96bppRGBFloat ? 3U : 4U;
        return copy_samples<float>(*frame.Get(), width, height, channels, 1.0);
    }
    ComPtr<IWICFormatConverter> converter;
    check(factory->CreateFormatConverter(&converter), "Could not create the heightmap format converter.");
    check(
        converter->Initialize(frame.Get(), GUID_WICPixelFormat64bppRGBA, WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom),
        "Could not convert the heightmap to numeric samples.");
    return copy_samples<std::uint16_t>(*converter.Get(), width, height, 4U, 1.0 / 65535.0);
}

core::LinearImage read_heightmap_image(std::filesystem::path const& path) {
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    if (!input || input.tellg() <= 0 || input.tellg() > static_cast<std::streamoff>(512ULL * 1024ULL * 1024ULL)) {
        throw std::runtime_error("Open a nonempty heightmap source smaller than 512 MiB.");
    }
    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(input.tellg()));
    if (input.seekg(0).fail() || input.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size())).fail()) {
        throw std::runtime_error("Could not read the complete heightmap source.");
    }
    return decode_heightmap_image(bytes);
}
} // namespace tajs::platform
