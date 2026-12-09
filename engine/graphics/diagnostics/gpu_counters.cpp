#include "engine/graphics/diagnostics/gpu_counters.h"

#include <array>
#include <cmath>
#include <cstring>
#include <stdexcept>

#if defined(TAJS_HAS_GPA)
#include <gpu_performance_api/gpu_perf_api.h>
#endif

namespace tajs::graphics {
struct GpuCounters::Impl {
    HMODULE     library = nullptr;
    HANDLE      mutex = nullptr;
    bool        owns_mutex = false;
    std::string version;
#if defined(TAJS_HAS_GPA)
    GpaFunctionTable           api;
    GpaContextId               context = nullptr;
    GpaSessionId               session = nullptr;
    GpaCommandListId           command_list = nullptr;
    bool                       initialized = false, begun = false, sampling = false;
    std::vector<std::uint32_t> selected;

    void check(GpaStatus status, char const* operation) const {
        if (status != kGpaStatusOk) {
            auto text = api.GpaGetStatusAsStr ? api.GpaGetStatusAsStr(status) : "unknown GPA status";
            throw std::runtime_error(std::string(operation) + ": " + (text ? text : "unknown") + " (" + std::to_string(status) + ")");
        }
    }
    GpuCounterDescription describe(std::uint32_t index) const {
        GpuCounterDescription result;
        result.index = index;
        char const* text = nullptr;
        check(api.GpaGetCounterName(session, index, &text), "GpaGetCounterName");
        result.name = text ? text : "";
        check(api.GpaGetCounterDescription(session, index, &text), "GpaGetCounterDescription");
        result.description = text ? text : "";
        check(api.GpaGetCounterGroup(session, index, &text), "GpaGetCounterGroup");
        result.group = text ? text : "";
        GpaUsageType usage{};
        check(api.GpaGetCounterUsageType(session, index, &usage), "GpaGetCounterUsageType");
        check(api.GpaGetUsageTypeAsStr(usage, &text), "GpaGetUsageTypeAsStr");
        result.unit = text ? text : "";
        GpaDataType type{};
        check(api.GpaGetCounterDataType(session, index, &type), "GpaGetCounterDataType");
        check(api.GpaGetDataTypeAsStr(type, &text), "GpaGetDataTypeAsStr");
        result.data_type = text ? text : "";
        GpaCounterSampleType sample_type{};
        check(api.GpaGetCounterSampleType(session, index, &sample_type), "GpaGetCounterSampleType");
        result.sample_type = static_cast<unsigned>(sample_type);
        GpaUuid uuid{};
        check(api.GpaGetCounterUuid(session, index, &uuid), "GpaGetCounterUuid");
        constexpr char hex[] = "0123456789abcdef";
        auto           bytes = reinterpret_cast<unsigned char const*>(&uuid);
        for (std::size_t i = 0; i < sizeof(uuid); ++i) {
            result.uuid += hex[bytes[i] >> 4U];
            result.uuid += hex[bytes[i] & 15U];
        }
        return result;
    }
#endif
    ~Impl() { close(); }
    void close_context() noexcept {
#if defined(TAJS_HAS_GPA)
        if (sampling && command_list) {
            api.GpaEndSample(command_list);
        }
        sampling = false;
        if (command_list) {
            api.GpaEndCommandList(command_list);
            command_list = nullptr;
        }
        if (session) {
            if (begun) {
                api.GpaAbortSession(session);
            }
            api.GpaDeleteSession(session);
            session = nullptr;
        }
        begun = false;
        if (context) {
            api.GpaCloseContext(context);
            context = nullptr;
        }
#endif
    }
    void close() noexcept {
        close_context();
#if defined(TAJS_HAS_GPA)
        if (initialized) {
            api.GpaDestroy();
            initialized = false;
        }
#endif
        if (library) {
            FreeLibrary(library);
            library = nullptr;
        }
        if (owns_mutex) {
            ReleaseMutex(mutex);
            owns_mutex = false;
        }
        if (mutex) {
            CloseHandle(mutex);
            mutex = nullptr;
        }
    }
};

GpuCounters::GpuCounters(std::filesystem::path const& path) : impl_(std::make_unique<Impl>()) {
#if defined(TAJS_HAS_GPA)
    if (!path.is_absolute()) {
        throw std::invalid_argument("GPUPerfAPI requires an absolute DLL path");
    }
    impl_->mutex = CreateMutexW(nullptr, FALSE, L"Local\\TajsEngine.GpuCounterWorker");
    if (!impl_->mutex) {
        throw std::runtime_error("Could not create the counter-worker mutex");
    }
    auto wait = WaitForSingleObject(impl_->mutex, 0);
    if (wait != WAIT_OBJECT_0 && wait != WAIT_ABANDONED) {
        throw std::runtime_error("Another TajsEngine counter worker is active");
    }
    impl_->owns_mutex = true;
    impl_->library = LoadLibraryExW(path.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!impl_->library) {
        throw std::runtime_error("GPUPerfAPI DLL load failed: " + std::to_string(GetLastError()));
    }
    auto get_table = reinterpret_cast<GpaGetFuncTablePtrType>(GetProcAddress(impl_->library, "GpaGetFuncTable"));
    if (!get_table || get_table(&impl_->api) != kGpaStatusOk) {
        throw std::runtime_error("GPUPerfAPI function-table version mismatch");
    }
    impl_->check(impl_->api.GpaInitialize(kGpaInitializeDefaultBit), "GpaInitialize");
    impl_->initialized = true;
    GpaUInt32 major = 0, minor = 0, build = 0, update = 0;
    impl_->check(impl_->api.GpaGetVersion(&major, &minor, &build, &update), "GpaGetVersion");
    impl_->version = std::to_string(major) + "." + std::to_string(minor) + "." + std::to_string(build) + "." + std::to_string(update);
#else
    (void)path;
    throw std::runtime_error("GPUPerfAPI backend was not compiled; configure TAJS_GPA_SDK_ROOT");
#endif
}
GpuCounters::~GpuCounters() = default;
void GpuCounters::open(ID3D12Device& device) {
#if defined(TAJS_HAS_GPA)
    if (impl_->context) {
        throw std::logic_error("GPUPerfAPI context already open");
    }
    impl_->check(
        impl_->api.GpaOpenContext(&device, kGpaOpenContextClockModeNoneBit | kGpaOpenContextEnableHardwareCountersBit, &impl_->context),
        "GpaOpenContext (no clock changes)");
    GpaContextSampleTypeFlags supported{};
    impl_->check(impl_->api.GpaGetSupportedSampleTypes(impl_->context, &supported), "GpaGetSupportedSampleTypes");
    if (!(supported & kGpaContextSampleTypeDiscreteCounter)) {
        throw std::runtime_error("Device does not support discrete counter sessions");
    }
    impl_->check(impl_->api.GpaCreateSession(impl_->context, kGpaSessionSampleTypeDiscreteCounter, &impl_->session), "GpaCreateSession");
#else
    (void)device;
#endif
}
std::vector<GpuCounterDescription> GpuCounters::enumerate() const {
    std::vector<GpuCounterDescription> result;
#if defined(TAJS_HAS_GPA)
    GpaUInt32 count = 0;
    impl_->check(impl_->api.GpaGetNumCounters(impl_->session, &count), "GpaGetNumCounters");
    if (count > 65536) {
        throw std::runtime_error("GPUPerfAPI returned an unreasonable counter count");
    }
    for (GpaUInt32 index = 0; index < count; ++index) {
        result.push_back(impl_->describe(index));
    }
#endif
    return result;
}
unsigned GpuCounters::select(std::span<std::string const> names) {
#if defined(TAJS_HAS_GPA)
    if (names.empty() || names.size() > 1024) {
        throw std::invalid_argument("Select between 1 and 1024 named counters");
    }
    impl_->check(impl_->api.GpaDisableAllCounters(impl_->session), "GpaDisableAllCounters");
    for (auto const& name : names) {
        impl_->check(impl_->api.GpaEnableCounterByName(impl_->session, name.c_str()), "GpaEnableCounterByName");
    }
    GpaUInt32 count = 0, passes = 0;
    impl_->check(impl_->api.GpaGetNumEnabledCounters(impl_->session, &count), "GpaGetNumEnabledCounters");
    impl_->selected.clear();
    for (GpaUInt32 ordinal = 0; ordinal < count; ++ordinal) {
        GpaUInt32 index = 0;
        impl_->check(impl_->api.GpaGetEnabledIndex(impl_->session, ordinal, &index), "GpaGetEnabledIndex");
        // GPA 4.4 defines only these two data types. Validate before any GPU
        // replay so an incompatible future runtime cannot fail after rendering.
        GpaDataType type{};
        impl_->check(impl_->api.GpaGetCounterDataType(impl_->session, index, &type), "GpaGetCounterDataType");
        if (type != kGpaDataTypeUint64 && type != kGpaDataTypeFloat64) {
            throw std::runtime_error("Unsupported GPUPerfAPI discrete result type");
        }
        impl_->selected.push_back(index);
    }
    impl_->check(impl_->api.GpaGetPassCount(impl_->session, &passes), "GpaGetPassCount");
    return passes;
#else
    (void)names;
    return 0;
#endif
}
void GpuCounters::begin() {
#if defined(TAJS_HAS_GPA)
    impl_->check(impl_->api.GpaBeginSession(impl_->session), "GpaBeginSession");
    impl_->begun = true;
#endif
}
void GpuCounters::begin_sample(ID3D12GraphicsCommandList& list, unsigned pass, unsigned sample) {
#if defined(TAJS_HAS_GPA)
    if (impl_->command_list) {
        throw std::logic_error("Nested GPU counter samples are not supported");
    }
    impl_->check(impl_->api.GpaBeginCommandList(impl_->session, pass, &list, kGpaCommandListPrimary, &impl_->command_list),
                 "GpaBeginCommandList");
    impl_->check(impl_->api.GpaBeginSample(sample, impl_->command_list), "GpaBeginSample");
    impl_->sampling = true;
#else
    (void)list;
    (void)pass;
    (void)sample;
#endif
}
void GpuCounters::end_sample() {
#if defined(TAJS_HAS_GPA)
    impl_->check(impl_->api.GpaEndSample(impl_->command_list), "GpaEndSample");
    impl_->sampling = false;
    impl_->check(impl_->api.GpaEndCommandList(impl_->command_list), "GpaEndCommandList");
    impl_->command_list = nullptr;
#endif
}
void GpuCounters::end() {
#if defined(TAJS_HAS_GPA)
    impl_->check(impl_->api.GpaEndSession(impl_->session), "GpaEndSession");
    impl_->begun = false;
#endif
}
bool GpuCounters::ready() const {
#if defined(TAJS_HAS_GPA)
    auto status = impl_->api.GpaIsSessionComplete(impl_->session);
    if (status == kGpaStatusResultNotReady) {
        return false;
    }
    impl_->check(status, "GpaIsSessionComplete");
    return true;
#else
    return false;
#endif
}
std::vector<GpuCounterValue> GpuCounters::values(unsigned sample) const {
    std::vector<GpuCounterValue> result;
#if defined(TAJS_HAS_GPA)
    size_t bytes = 0;
    impl_->check(impl_->api.GpaGetSampleResultSize(impl_->session, sample, &bytes), "GpaGetSampleResultSize");
    if (bytes != impl_->selected.size() * sizeof(std::uint64_t)) {
        throw std::runtime_error("Unexpected discrete-counter result layout");
    }
    std::vector<std::uint64_t> data(impl_->selected.size());
    impl_->check(impl_->api.GpaGetSampleResult(impl_->session, sample, bytes, data.data()), "GpaGetSampleResult");
    for (std::size_t i = 0; i < data.size(); ++i) {
        GpuCounterValue value{.counter = impl_->describe(impl_->selected[i])};
        GpaDataType     type{};
        impl_->check(impl_->api.GpaGetCounterDataType(impl_->session, impl_->selected[i], &type), "GpaGetCounterDataType");
        value.is_integer = type == kGpaDataTypeUint64;
        if (value.is_integer) {
            value.integer = data[i];
            value.value = static_cast<double>(data[i]);
        } else if (type == kGpaDataTypeFloat64) {
            std::memcpy(&value.value, &data[i], sizeof(double));
            if (!std::isfinite(value.value)) {
                throw std::runtime_error("GPUPerfAPI returned a nonfinite counter");
            }
        } else {
            throw std::runtime_error("Unsupported GPUPerfAPI discrete result type");
        }
        result.push_back(std::move(value));
    }
#else
    (void)sample;
#endif
    return result;
}
void GpuCounters::close() noexcept { impl_->close_context(); }
std::string GpuCounters::version() const { return impl_->version; }
bool GpuCounters::compiled() {
#if defined(TAJS_HAS_GPA)
    return true;
#else
    return false;
#endif
}
} // namespace tajs::graphics
