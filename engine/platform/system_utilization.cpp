#include "engine/platform/system_utilization.h"
#include "engine/core/log.h"

#include <pdh.h>
#include <pdhmsg.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <format>
#include <map>
#include <memory>
#include <mutex>
#include <new>
#include <ranges>
#include <string_view>

namespace tajs::platform
    {
    namespace
        {
        struct Query
            {
            PDH_HQUERY handle = nullptr;

            ~Query()
                {
                if (handle != nullptr)
                    {
                    if (auto const status = PdhCloseQuery(handle); status != ERROR_SUCCESS)
                        {
                        log_format(core::LogLevel::Debug, "telemetry", "PDH query close failed (status 0x{:08X})",
                                         static_cast <DWORD>(status));
                        }
                    }
                }
            };

        bool valid(PDH_FMT_COUNTERVALUE const & value)
            {
            return (value . CStatus == PDH_CSTATUS_VALID_DATA || value . CStatus == PDH_CSTATUS_NEW_DATA) &&
                   std::isfinite(value . doubleValue) && value . doubleValue >= 0.0;
            }

        PDH_HCOUNTER add_counter(PDH_HQUERY const query, wchar_t const * path)
            {
            PDH_HCOUNTER counter = nullptr;
            return PdhAddEnglishCounterW(query, path, 0U, &counter) == ERROR_SUCCESS ? counter : nullptr;
            }

        int percent(double const value)
            {
            return static_cast <int>(std::lround(std::clamp(value, 0.0, 100.0)));
            }

        int cpu_load(PDH_HCOUNTER const counter)
            {
            PDH_FMT_COUNTERVALUE value{};
            return counter != nullptr && PdhGetFormattedCounterValue(counter, PDH_FMT_DOUBLE, nullptr, &value) == ERROR_SUCCESS &&
                   valid(value) ?
                       percent(value . doubleValue) :
                       -1;
            }

        int gpu_load(PDH_HCOUNTER const counter, std::wstring_view const adapter, std::unique_ptr <std::byte[]> & buffer, DWORD & capacity) try
            {
            DWORD size  = 0U;
            DWORD count = 0U;
            if (counter == nullptr || PdhGetFormattedCounterArrayW(counter, PDH_FMT_DOUBLE, &size, &count, nullptr) != static_cast <PDH_STATUS>(PDH_MORE_DATA) ||
                size == 0U)
                {
                return -1;
                }
            if (size > capacity)
                {
                // PDH packs its records and their instance names into one byte buffer.
                buffer = std::make_unique_for_overwrite <std::byte[]>(size);
                capacity = size;
                }
            size = capacity;
            auto const values = reinterpret_cast <PDH_FMT_COUNTERVALUE_ITEM_W *>(buffer . get());
            if (PdhGetFormattedCounterArrayW(counter, PDH_FMT_DOUBLE, &size, &count, values) != ERROR_SUCCESS ||
                size > capacity || count > size / sizeof(*values))
                {
                return -1;
                }
            // Instances identify a process, adapter, physical node and engine. Sum processes
            // on each engine, then report the busiest engine on this rendering adapter.
            std::map <std::wstring_view, double> engines;
            for (DWORD i = 0U; i < count; ++i)
                {
                auto const & item          = values[i];
                auto const * instance_name = item . szName;
                auto const & sample        = item . FmtValue;
                if (instance_name == nullptr || !valid(sample))
                    {
                    continue;
                    }
                std::wstring_view const name  = instance_name;
                auto const              match = name . find(L"_luid_");
                if (match == std::wstring_view::npos || name . size() - match < adapter . size() ||
                    CompareStringOrdinal(
                                         name . data() + match,
                                         static_cast <int>(adapter . size()),
                                         adapter . data(),
                                         static_cast <int>(adapter . size()),
                                         TRUE
                                        ) != CSTR_EQUAL)
                    {
                    continue;
                    }
                auto const start = match + adapter . size();
                if (auto const type = name . find(L"_engtype_", start); type != std::wstring_view::npos)
                    {
                    engines[name . substr(start, type - start)] += sample . doubleValue;
                    }
                }
            double busiest = -1.0;
            for (auto const utilization : std::views::values(engines))
                {
                busiest = std::max(busiest, utilization);
                }
            return busiest < 0.0 ? -1 : percent(busiest);
            }
        catch (std::bad_alloc const &)
            {
            return -1;
            }
        } // namespace

    SystemUtilization::SystemUtilization(std::optional <LUID> adapter)
        : worker_(
                  [this, adapter](std::stop_token const & stop)
                      {
                      Query query;
                      if (PdhOpenQueryW(nullptr, 0U, &query . handle) != ERROR_SUCCESS)
                          {
                          return;
                          }
                      auto const cpu = add_counter(query . handle, L"\\Processor Information(_Total)\\% Processor Time");
                      auto const gpu = adapter ? add_counter(query . handle, L"\\GPU Engine(*)\\Utilization Percentage") : nullptr;
                      if (cpu == nullptr && gpu == nullptr)
                          {
                          return;
                          }
                      std::wstring adapter_name;
                      if (adapter)
                          {
                          adapter_name = std::format(
                                                     L"_luid_0x{:08x}_0x{:08x}_phys_",
                                                     static_cast <std::uint32_t>(adapter -> HighPart),
                                                     static_cast <std::uint32_t>(adapter -> LowPart)
                                                    );
                          }
                      std::unique_ptr <std::byte[]> buffer;
                      DWORD                        capacity = 0;
                      std::mutex                  mutex;
                      std::condition_variable_any wake;
                      std::unique_lock            lock(mutex);
                      // Rate counters need a previous sample before they can produce a formatted value.
                      static_cast <void>(PdhCollectQueryData(query . handle));
                      while (!stop . stop_requested())
                          {
                          static_cast <void>(wake . wait_for(lock, stop, std::chrono::seconds(1), [] { return false; }));
                          if (stop . stop_requested())
                              {
                              break;
                              }
                          bool const collected = PdhCollectQueryData(query . handle) == ERROR_SUCCESS;
                          cpu_ . store(collected ? cpu_load(cpu) : -1);
                          gpu_ . store(collected ? gpu_load(gpu, adapter_name, buffer, capacity) : -1);
                          }
                      }
                 ) {}
    } // namespace tajs::platform
