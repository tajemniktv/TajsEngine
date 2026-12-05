#include "engine/platform/image.h"

#include <objbase.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <limits>
#include <stdexcept>

namespace tajs::platform {
namespace {
using Microsoft::WRL::ComPtr;

constexpr std::array<std::uint8_t, 8> png_signature{137, 80, 78, 71, 13, 10, 26, 10};
constexpr std::array<std::uint8_t, 3> jpeg_signature{255, 216, 255};
constexpr unsigned max_texture_extent = 16'384;

void check_decode(HRESULT result, const char *message) {
    if (FAILED(result)) {
        throw std::runtime_error(message);
    }
}

class DecodeApartment {
public:
    DecodeApartment() {
        const HRESULT result = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        // WIC can also decode on a thread the host initialized as multithreaded.
        if (result != RPC_E_CHANGED_MODE) {
            check_decode(result, "Could not initialize COM for texture decoding.");
            uninitialize_ = true;
        }
    }

    ~DecodeApartment() {
        if (uninitialize_) {
            CoUninitialize();
        }
    }

    DecodeApartment(const DecodeApartment &) = delete;
    DecodeApartment &operator=(const DecodeApartment &) = delete;

private:
    bool uninitialize_ = false;
};

} // namespace

RgbaImage decode_texture_image(std::span<const std::uint8_t> encoded, unsigned maximum_output_extent) {
    const GUID *container = nullptr;
    if (std::ranges::starts_with(encoded, png_signature)) {
        container = &GUID_ContainerFormatPng;
    } else if (std::ranges::starts_with(encoded, jpeg_signature)) {
        container = &GUID_ContainerFormatJpeg;
    } else {
        throw std::invalid_argument("A texture image must be PNG or JPEG.");
    }
    if (encoded.size() > std::numeric_limits<DWORD>::max()) {
        throw std::invalid_argument("The compressed texture exceeds the WIC stream size limit.");
    }

    const DecodeApartment apartment;
    ComPtr<IWICImagingFactory> factory;
    check_decode(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory)),
                 "Could not open Windows Imaging Component.");
    // IWICStream takes a writable backing buffer. Keep that separate from the immutable asset data.
    std::vector<std::uint8_t> backing(encoded.begin(), encoded.end());
    ComPtr<IWICStream> stream;
    check_decode(factory->CreateStream(&stream), "Could not create a texture decode stream.");
    check_decode(stream->InitializeFromMemory(backing.data(), static_cast<DWORD>(backing.size())),
                 "Could not open the compressed texture stream.");
    ComPtr<IWICBitmapDecoder> decoder;
    check_decode(factory->CreateDecoder(*container, nullptr, &decoder), "Could not create the texture decoder.");
    check_decode(decoder->Initialize(stream.Get(), WICDecodeMetadataCacheOnDemand), "Could not decode the texture image.");
    ComPtr<IWICBitmapFrameDecode> frame;
    check_decode(decoder->GetFrame(0, &frame), "The texture image has no decodable frame.");

    RgbaImage image;
    check_decode(frame->GetSize(&image.width, &image.height), "Could not read the texture image size.");
    if (image.width == 0 || image.height == 0 || image.width > max_texture_extent || image.height > max_texture_extent) {
        throw std::invalid_argument("A texture image must have dimensions between 1 and 16384 pixels.");
    }
    auto *source = static_cast<IWICBitmapSource *>(frame.Get());
    ComPtr<IWICBitmapScaler> scaler;
    const auto longest = std::max(image.width, image.height);
    if (maximum_output_extent != 0 && maximum_output_extent < longest) {
        image.width = std::max(1u, image.width * maximum_output_extent / longest);
        image.height = std::max(1u, image.height * maximum_output_extent / longest);
        check_decode(factory->CreateBitmapScaler(&scaler), "Could not create a texture preview scaler.");
        check_decode(scaler->Initialize(source, image.width, image.height, WICBitmapInterpolationModeFant),
                     "Could not resize the texture preview.");
        source = scaler.Get();
    }
    ComPtr<IWICFormatConverter> converter;
    check_decode(factory->CreateFormatConverter(&converter), "Could not create the texture pixel format converter.");
    check_decode(converter->Initialize(source, GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone,
                                       nullptr, 0.0, WICBitmapPaletteTypeCustom),
                 "Could not extract RGBA pixels from the texture image.");
    const unsigned stride = image.width * 4;
    image.pixels.resize(static_cast<std::size_t>(stride) * image.height);
    check_decode(converter->CopyPixels(nullptr, stride, static_cast<UINT>(image.pixels.size()), image.pixels.data()),
                 "Could not read the decoded texture pixels.");
    return image;
}

} // namespace tajs::platform
