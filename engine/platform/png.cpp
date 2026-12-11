#include "engine/platform/png.h"
#include "engine/platform/atomic_file.h"
#include "engine/platform/wic_apartment.h"

#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <limits>
#include <ostream>
#include <stdexcept>
#include <utility>

namespace tajs::platform {
namespace {
void check(HRESULT const result, char const* message) {
    if (FAILED(result)) {
        throw std::runtime_error(message);
    }
}

} // namespace

void write_png(std::filesystem::path const& path, unsigned const width, unsigned const height, std::vector<std::uint8_t> rgba) {
    constexpr UINT channels = 4U;
    constexpr UINT buffer_limit = std::numeric_limits<UINT>::max();
    if (width == 0U || height == 0U || width > buffer_limit / channels) {
        throw std::invalid_argument("PNG dimensions are invalid or exceed the WIC stride limit.");
    }
    UINT const stride = width * channels;
    if (height > buffer_limit / stride || rgba.size() != static_cast<std::size_t>(stride) * height) {
        throw std::invalid_argument("PNG pixel data does not match the dimensions or exceeds the WIC buffer limit.");
    }
    WicApartment const apartment{"Could not initialize COM for PNG export."};
    using Microsoft::WRL::ComPtr;
    ComPtr<IWICImagingFactory> factory;
    check(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory)),
          "Could not open Windows Imaging Component.");
    ComPtr<IStream> stream;
    check(CreateStreamOnHGlobal(nullptr, TRUE, &stream), "Could not create a PNG stream.");
    ComPtr<IWICBitmapEncoder> encoder;
    check(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder), "Could not create the PNG encoder.");
    check(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache), "Could not initialize the PNG encoder.");
    ComPtr<IWICBitmapFrameEncode> frame;
    check(encoder->CreateNewFrame(&frame, nullptr), "Could not create the PNG frame.");
    check(frame->Initialize(nullptr), "Could not initialize the PNG frame.");
    check(frame->SetSize(width, height), "Could not set the PNG dimensions.");
    WICPixelFormatGUID format = GUID_WICPixelFormat32bppBGRA;
    check(frame->SetPixelFormat(&format), "Could not set the PNG format.");
    if (format != GUID_WICPixelFormat32bppBGRA) {
        throw std::runtime_error("The PNG encoder did not accept BGRA pixels.");
    }
    for (std::size_t offset = 0U; offset < rgba.size(); offset += channels) {
        std::swap(rgba[offset], rgba[offset + 2U]);
    }
    check(frame->WritePixels(height, stride, static_cast<UINT>(rgba.size()), rgba.data()), "Could not write PNG pixels.");
    check(frame->Commit(), "Could not commit the PNG frame.");
    check(encoder->Commit(), "Could not finish the PNG.");
    STATSTG stats{};
    check(stream->Stat(&stats, STATFLAG_NONAME), "Could not determine the encoded PNG size.");
    check(stream->Seek({}, STREAM_SEEK_SET, nullptr), "Could not rewind the PNG stream.");
    write_atomic_file(path, [&stream, remaining = stats.cbSize.QuadPart](std::ostream& out) mutable {
        std::array<char, 64U * 1024U> bytes;
        while (remaining > 0) {
            auto const requested = static_cast<ULONG>(std::min<ULONGLONG>(remaining, bytes.size()));
            ULONG      count = 0;
            check(stream->Read(bytes.data(), requested, &count), "Could not read the encoded PNG.");
            if (count != requested || !out.write(bytes.data(), static_cast<std::streamsize>(count))) {
                throw std::runtime_error("Could not write the encoded PNG.");
            }
            remaining -= count;
        }
    });
}
} // namespace tajs::platform
