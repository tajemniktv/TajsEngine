#pragma once

#include "thirdparty/amd-fsr-api/api/include/ffx_api.h"

#include <string>

namespace tajs::graphics {
// The signed provider is shared by upscaling and the presentation swap chain.
// It stays loaded until process exit because externally held COM surfaces may
// retain code in the provider after their owning view has closed.
class FsrApi {
public:
    static FsrApi const& instance();
    bool available() const { return create && destroy && configure && query && dispatch; }
    std::string const& error() const { return error_; }
    std::string provider(ffxContext context) const;
    static void check(ffxReturnCode_t result, char const* operation);

    PfnFfxCreateContext  create = nullptr;
    PfnFfxDestroyContext destroy = nullptr;
    PfnFfxConfigure      configure = nullptr;
    PfnFfxQuery          query = nullptr;
    PfnFfxDispatch       dispatch = nullptr;

private:
    FsrApi();
    std::string error_;
};
} // namespace tajs::graphics
