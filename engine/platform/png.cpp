#include "engine/platform/png.h"

#include <objbase.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <limits>
#include <stdexcept>
#include <utility>

namespace tajs::platform
    {
    namespace
        {
        void check(HRESULT result, char const * message)
            {
            if (FAILED(result))
                {
                throw std::runtime_error(message);
                }
            }

        class ComApartment
            {
            public:
                ComApartment() { check(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED), "Could not initialize COM for PNG export."); }
                ~ComApartment() { CoUninitialize(); }
                ComApartment(ComApartment const &)             = delete;
                ComApartment & operator=(ComApartment const &) = delete;
            };
        } // namespace

    void write_png(
            std::filesystem::path const & path,
            unsigned                      width,
            unsigned                      height,
            std::vector <std::uint8_t>    rgba
            )
        {
        constexpr UINT channels = 4U;
        constexpr UINT buffer_limit = std::numeric_limits <UINT>::max();
        if (width == 0U || height == 0U || width > buffer_limit / channels)
            {
            throw std::invalid_argument("PNG dimensions are invalid or exceed the WIC stride limit.");
            }
        UINT const stride = width * channels;
        if (height > buffer_limit / stride || rgba . size() != static_cast <std::size_t>(stride) * height)
            {
            throw std::invalid_argument("PNG pixel data does not match the dimensions or exceeds the WIC buffer limit.");
            }
        ComApartment const apartment;
        using Microsoft::WRL::ComPtr;
        ComPtr <IWICImagingFactory> factory;
        check(
              CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory)),
              "Could not open Windows Imaging Component."
             );
        ComPtr <IWICStream> stream;
        check(factory -> CreateStream(&stream), "Could not create a PNG stream.");
        check(stream -> InitializeFromFilename(path . c_str(), GENERIC_WRITE), "Could not open the PNG destination.");
        ComPtr <IWICBitmapEncoder> encoder;
        check(factory -> CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder), "Could not create the PNG encoder.");
        check(encoder -> Initialize(stream . Get(), WICBitmapEncoderNoCache), "Could not initialize the PNG encoder.");
        ComPtr <IWICBitmapFrameEncode> frame;
        check(encoder -> CreateNewFrame(&frame, nullptr), "Could not create the PNG frame.");
        check(frame -> Initialize(nullptr), "Could not initialize the PNG frame.");
        check(frame -> SetSize(width, height), "Could not set the PNG dimensions.");
        WICPixelFormatGUID format = GUID_WICPixelFormat32bppBGRA;
        check(frame -> SetPixelFormat(&format), "Could not set the PNG format.");
        if (format != GUID_WICPixelFormat32bppBGRA)
            {
            throw std::runtime_error("The PNG encoder did not accept BGRA pixels.");
            }
        for (std::size_t offset = 0U; offset < rgba . size(); offset += channels)
            {
            std::swap(rgba[offset], rgba[offset + 2U]);
            }
        check(frame -> WritePixels(height, stride, static_cast <UINT>(rgba . size()), rgba . data()), "Could not write PNG pixels.");
        check(frame -> Commit(), "Could not commit the PNG frame.");
        check(encoder -> Commit(), "Could not finish the PNG.");
        }
    } // namespace tajs::platform
