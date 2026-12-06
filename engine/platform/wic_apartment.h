#pragma once

#include <objbase.h>

#include <stdexcept>

namespace tajs::platform
    {
    class WicApartment
        {
        public:
            explicit WicApartment(char const * failure)
                {
                auto const result = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
                // WIC also works in the apartment already chosen by the caller.
                if (result == RPC_E_CHANGED_MODE)
                    {
                    return;
                    }
                if (FAILED(result))
                    {
                    throw std::runtime_error(failure);
                    }
                uninitialize_ = true;
                }

            ~WicApartment()
                {
                if (uninitialize_)
                    {
                    CoUninitialize();
                    }
                }

            WicApartment(WicApartment const &)             = delete;
            WicApartment & operator=(WicApartment const &) = delete;

        private:
            bool uninitialize_ = false;
        };
    } // namespace tajs::platform
