#include "engine/platform/image.h"
#include "engine/platform/wic_apartment.h"
#include "engine/platform/tga_image.h"
#include "engine/platform/dds_image.h"
#include "engine/platform/texture_container.h"
#include "engine/platform/exr_image.h"
#include "engine/platform/hdr_image.h"

#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <limits>
#include <stdexcept>

namespace tajs::platform {
namespace {
using Microsoft::WRL::ComPtr;

constexpr std::array<std::uint8_t, 8U> png_signature{137U, 80U, 78U, 71U, 13U, 10U, 26U, 10U};
constexpr std::array<std::uint8_t, 3U> jpeg_signature{255U, 216U, 255U};
constexpr unsigned                     max_texture_extent = 16'384U;

void check_decode(HRESULT const result, char const* message) {
    if (FAILED(result)) {
        throw std::runtime_error(message);
    }
}

GUID const& texture_container(std::span<std::uint8_t const> encoded) {
    if (encoded.size() > std::numeric_limits<DWORD>::max()) {
        throw std::invalid_argument("The compressed texture exceeds the WIC stream size limit.");
    }
    if (std::ranges::starts_with(encoded, png_signature)) {
        return GUID_ContainerFormatPng;
    }
    if (std::ranges::starts_with(encoded, jpeg_signature)) {
        return GUID_ContainerFormatJpeg;
    }
    if (encoded.size() >= 4 && ((encoded[0] == 'I' && encoded[1] == 'I' && encoded[2] == 42 && encoded[3] == 0) ||
                                (encoded[0] == 'M' && encoded[1] == 'M' && encoded[2] == 0 && encoded[3] == 42)))
        return GUID_ContainerFormatTiff;
    if (encoded.size() >= 2 && encoded[0] == 'B' && encoded[1] == 'M')
        return GUID_ContainerFormatBmp;
    return GUID_NULL;
}

class TextureFrame {
public:
    explicit TextureFrame(std::span<std::uint8_t const> encoded) {
        auto const& container = texture_container(encoded);
        check_decode(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory_)),
                     "Could not open Windows Imaging Component.");
        if (container == GUID_NULL) {
            if (is_hdr_image(encoded)) {
                auto const linear = decode_hdr_image(encoded);
                decoded_ = {.width = linear.width, .height = linear.height, .pixels = std::vector<std::uint8_t>(linear.pixels.size())};
                for (std::size_t i = 0; i < linear.pixels.size(); ++i) {
                    decoded_.pixels[i] = static_cast<std::uint8_t>(std::clamp(linear.pixels[i], 0.F, 1.F) * 255.F + .5F);
                }
            } else
                decoded_ = is_dds_image(encoded)                              ? decode_dds_image(encoded)
                           : is_ktx2_image(encoded) || is_webp_image(encoded) ? decode_compressed_texture(encoded)
                                                                              : decode_tga_image(encoded);
            ComPtr<IWICBitmap> bitmap;
            check_decode(factory_->CreateBitmapFromMemory(decoded_.width, decoded_.height, GUID_WICPixelFormat32bppRGBA,
                                                          decoded_.width * 4U, static_cast<UINT>(decoded_.pixels.size()),
                                                          decoded_.pixels.data(), &bitmap),
                         "Could not create a decoded texture bitmap.");
            bitmap_ = bitmap;
            return;
        }
        backing_.assign(encoded.begin(), encoded.end());
        check_decode(factory_->CreateStream(&stream_), "Could not create a texture decode stream.");
        check_decode(stream_->InitializeFromMemory(backing_.data(), static_cast<DWORD>(backing_.size())),
                     "Could not open the compressed texture stream.");
        check_decode(factory_->CreateDecoder(container, nullptr, &decoder_), "Could not create the texture decoder.");
        check_decode(decoder_->Initialize(stream_.Get(), WICDecodeMetadataCacheOnDemand), "Could not decode the texture image.");
        ComPtr<IWICBitmapFrameDecode> frame;
        check_decode(decoder_->GetFrame(0U, &frame), "The texture image has no decodable frame.");
        bitmap_ = frame;
    }

    [[nodiscard]] IWICImagingFactory* imaging_factory() const noexcept { return factory_.Get(); }
    [[nodiscard]] IWICBitmapSource* bitmap() const noexcept { return bitmap_.Get(); }

    [[nodiscard]] ImageExtent dimensions() const {
        ImageExtent result{};
        check_decode(bitmap_->GetSize(&result.width, &result.height), "Could not read the texture image size.");
        if (result.width == 0U || result.height == 0U || result.width > max_texture_extent || result.height > max_texture_extent) {
            throw std::invalid_argument("A texture image must have dimensions between 1 and 16384 pixels.");
        }
        return result;
    }

private:
    WicApartment apartment_{"Could not initialize COM for texture decoding."};
    // IWICStream takes a writable backing buffer. Keep it separate from the immutable asset data.
    std::vector<std::uint8_t>  backing_;
    RgbaImage                  decoded_;
    ComPtr<IWICStream>         stream_;
    ComPtr<IWICBitmapDecoder>  decoder_;
    ComPtr<IWICImagingFactory> factory_;
    ComPtr<IWICBitmapSource>   bitmap_;
};
} // namespace

ImageExtent texture_image_dimensions(std::span<std::uint8_t const> const encoded) {
    if (is_exr_image(encoded))
        return exr_image_dimensions(encoded);
    if (is_hdr_image(encoded)) {
        auto const image = decode_hdr_image(encoded);
        return {image.width, image.height};
    }
    if (is_dds_image(encoded)) {
        return dds_image_info(encoded).extent;
    }
    if (is_ktx2_image(encoded) || is_webp_image(encoded)) {
        return compressed_texture_dimensions(encoded);
    }
    return texture_container(encoded) == GUID_NULL ? tga_image_dimensions(encoded) : TextureFrame(encoded).dimensions();
}

RgbaImage decode_texture_image(std::span<std::uint8_t const> const encoded, unsigned const maximum_output_extent) {
    TextureFrame const texture(encoded);
    auto const [width, height] = texture.dimensions();
    RgbaImage                image{.width = width, .height = height, .pixels = {}};
    auto*                    source = texture.bitmap();
    auto* const              factory = texture.imaging_factory();
    ComPtr<IWICBitmapScaler> scaler;
    if (auto const longest = std::max(width, height); maximum_output_extent != 0U && maximum_output_extent < longest) {
        image.width = std::max(1U, image.width * maximum_output_extent / longest);
        image.height = std::max(1U, image.height * maximum_output_extent / longest);
        check_decode(factory->CreateBitmapScaler(&scaler), "Could not create a texture preview scaler.");
        check_decode(scaler->Initialize(source, image.width, image.height, WICBitmapInterpolationModeFant),
                     "Could not resize the texture preview.");
        source = scaler.Get();
    }
    ComPtr<IWICFormatConverter> converter;
    check_decode(factory->CreateFormatConverter(&converter), "Could not create the texture pixel format converter.");
    check_decode(
        converter->Initialize(source, GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom),
        "Could not extract RGBA pixels from the texture image.");
    unsigned const stride = image.width * 4U;
    image.pixels.resize(static_cast<std::size_t>(stride) * image.height);
    check_decode(converter->CopyPixels(nullptr, stride, static_cast<UINT>(image.pixels.size()), image.pixels.data()),
                 "Could not read the decoded texture pixels.");
    return image;
}

core::LinearImage decode_texture_unorm(std::span<std::uint8_t const> encoded) {
    TextureFrame const texture(encoded);
    auto const [width, height] = texture.dimensions();
    auto const count = std::size_t(width) * height * 4U;
    if (count > std::numeric_limits<UINT>::max() / sizeof(std::uint16_t)) {
        throw std::invalid_argument("The decoded UNORM image exceeds the WIC pixel-buffer limit.");
    }
    ComPtr<IWICFormatConverter> converter;
    check_decode(texture.imaging_factory()->CreateFormatConverter(&converter), "Could not create the UNORM pixel converter.");
    check_decode(converter->Initialize(texture.bitmap(), GUID_WICPixelFormat64bppRGBA, WICBitmapDitherTypeNone, nullptr, 0.0,
                                       WICBitmapPaletteTypeCustom),
                 "Could not retain the image's UNORM channel precision.");
    std::vector<std::uint16_t> samples(count);
    check_decode(converter->CopyPixels(nullptr, width * 8U, static_cast<UINT>(count * sizeof(std::uint16_t)),
                                       reinterpret_cast<BYTE*>(samples.data())),
                 "Could not decode 16-bit UNORM image channels.");
    core::LinearImage result{.width = width, .height = height, .pixels = std::vector<float>(count)};
    std::ranges::transform(samples, result.pixels.begin(), [](std::uint16_t value) { return float(value) / 65535.F; });
    return result;
}

std::vector<std::uint8_t> encode_texture_png(RgbaImage const& image) {
    if (image.width == 0 || image.height == 0 || image.width > max_texture_extent || image.height > max_texture_extent ||
        image.pixels.size() != std::size_t(image.width) * image.height * 4U) {
        throw std::invalid_argument("PNG image dimensions and RGBA pixels must agree.");
    }
    WicApartment const         apartment{"Could not initialize COM for PNG encoding."};
    ComPtr<IWICImagingFactory> factory;
    check_decode(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory)),
                 "Could not open Windows Imaging Component.");
    ComPtr<IStream> stream;
    check_decode(CreateStreamOnHGlobal(nullptr, TRUE, &stream), "Could not create an in-memory PNG stream.");
    ComPtr<IWICBitmapEncoder> encoder;
    check_decode(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder), "Could not create a PNG encoder.");
    check_decode(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache), "Could not initialize PNG encoding.");
    ComPtr<IWICBitmapFrameEncode> frame;
    check_decode(encoder->CreateNewFrame(&frame, nullptr), "Could not create a PNG frame.");
    check_decode(frame->Initialize(nullptr), "Could not initialize a PNG frame.");
    check_decode(frame->SetSize(image.width, image.height), "Could not set PNG dimensions.");
    WICPixelFormatGUID format = GUID_WICPixelFormat32bppBGRA;
    check_decode(frame->SetPixelFormat(&format), "Could not set the PNG pixel format.");
    if (format != GUID_WICPixelFormat32bppBGRA) {
        throw std::runtime_error("PNG encoder did not accept BGRA pixels.");
    }
    auto pixels = image.pixels;
    for (std::size_t offset = 0; offset < pixels.size(); offset += 4) {
        std::swap(pixels[offset], pixels[offset + 2]);
    }
    check_decode(frame->WritePixels(image.height, image.width * 4U, static_cast<UINT>(pixels.size()), pixels.data()),
                 "Could not write PNG pixels.");
    check_decode(frame->Commit(), "Could not commit PNG pixels.");
    check_decode(encoder->Commit(), "Could not finish PNG encoding.");
    STATSTG stats{};
    check_decode(stream->Stat(&stats, STATFLAG_NONAME), "Could not read the encoded PNG size.");
    if (stats.cbSize.QuadPart == 0 || stats.cbSize.QuadPart > std::numeric_limits<ULONG>::max()) {
        throw std::runtime_error("Encoded PNG exceeds the supported memory stream size.");
    }
    std::vector<std::uint8_t> encoded(static_cast<std::size_t>(stats.cbSize.QuadPart));
    check_decode(stream->Seek({}, STREAM_SEEK_SET, nullptr), "Could not rewind the encoded PNG.");
    ULONG read = 0;
    check_decode(stream->Read(encoded.data(), static_cast<ULONG>(encoded.size()), &read), "Could not read the encoded PNG.");
    if (read != encoded.size()) {
        throw std::runtime_error("Encoded PNG stream ended early.");
    }
    return encoded;
}
} // namespace tajs::platform
