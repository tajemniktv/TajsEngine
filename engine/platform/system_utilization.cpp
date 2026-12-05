#include "engine/platform/system_utilization.h"

#include <pdh.h>
#include <pdhmsg.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <format>
#include <map>
#include <mutex>
#include <string_view>
#include <vector>

namespace tajs::platform
    {
    namespace
        {
        struct Query
            {
            PDH_HQUERY handle = nullptr;

            ~Query()
                {
                if (handle)
                    PdhCloseQuery(handle);
                }
            };

        bool valid(const PDH_FMT_COUNTERVALUE & value)
            {
            return (value . CStatus == PDH_CSTATUS_VALID_DATA || value . CStatus == PDH_CSTATUS_NEW_DATA) &&
                   std::isfinite(value . doubleValue) && value . doubleValue >= 0;
            }

        PDH_HCOUNTER add_counter(PDH_HQUERY query, const wchar_t * path)
            {
            PDH_HCOUNTER counter = nullptr;
            return PdhAddEnglishCounterW(query, path, 0, &counter) == ERROR_SUCCESS ? counter : nullptr;
            }

        int percent(double value)
            {
            return static_cast <int>(std::lround(std::clamp(value, 0.0, 100.0)));
            }

        int cpu_load(PDH_HCOUNTER counter)
            {
            PDH_FMT_COUNTERVALUE value{};
            return counter && PdhGetFormattedCounterValue(counter, PDH_FMT_DOUBLE, nullptr, &value) == ERROR_SUCCESS &&
                   valid(value) ?
                       percent(value . doubleValue) :
                       -1;
            }

        int gpu_load(PDH_HCOUNTER counter, std::wstring_view adapter, std::vector <std::uint64_t> & buffer)
            {
            DWORD size  = 0;
            DWORD count = 0;
            if (!counter || PdhGetFormattedCounterArrayW(counter, PDH_FMT_DOUBLE, &size, &count, nullptr) != static_cast <PDH_STATUS>(PDH_MORE_DATA) ||
                size == 0)
                {
                return -1;
                }
            buffer . resize((size + sizeof(std::uint64_t) - 1) / sizeof(std::uint64_t));
            const auto values = reinterpret_cast <PDH_FMT_COUNTERVALUE_ITEM_W *>(buffer . data());
            if (PdhGetFormattedCounterArrayW(counter, PDH_FMT_DOUBLE, &size, &count, values) != ERROR_SUCCESS)
                {
                return -1;
                }
            // Instances identify a process, adapter, physical node and engine. Sum processes
            // on each engine, then report the busiest engine on this rendering adapter.
            std::map <std::wstring_view, double> engines;
            for (DWORD i = 0; i < count; ++i)
                {
                const auto &            item  = values[i];
                if (!item . szName || !valid(item . FmtValue))
                    continue;
                const std::wstring_view name  = item . szName;
                const auto              match = name . find(L"_luid_");
                if (match == name . npos || name . size() - match < adapter . size() ||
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
                const auto start = match + adapter . size();
                if (const auto type = name . find(L"_engtype_", start); type != name . npos)
                    {
                    engines[name . substr(start, type - start)] += item . FmtValue . doubleValue;
                    }
                }
            double busiest = -1;
            for (const auto & [engine, utilization] : engines)
                {
                busiest = std::max(busiest, utilization);
                }
            return busiest < 0 ? -1 : percent(busiest);
            }
        } // namespace

    SystemUtilization::SystemUtilization(std::optional <LUID> adapter)
        : worker_(
                  [this, adapter](std::stop_token stop)
                      {
                      Query query;
                      if (PdhOpenQueryW(nullptr, 0, &query . handle) != ERROR_SUCCESS)
                          {
                          return;
                          }
                      const auto cpu = add_counter(query . handle, L"\\Processor Information(_Total)\\% Processor Time");
                      const auto gpu = adapter ? add_counter(query . handle, L"\\GPU Engine(*)\\Utilization Percentage") : nullptr;
                      if (!cpu && !gpu)
                          return;
                      std::wstring adapter_name;
                      if (adapter)
                          {
                          adapter_name = std::format(
                                                     L"_luid_0x{:08x}_0x{:08x}_phys_",
                                                     static_cast <std::uint32_t>(adapter -> HighPart),
                                                     static_cast <std::uint32_t>(adapter -> LowPart)
                                                    );
                          }
                      std::vector <std::uint64_t> buffer;
                      std::mutex                  mutex;
                      std::condition_variable_any wake;
                      std::unique_lock            lock(mutex);
                      // Rate counters need a previous sample before they can produce a formatted value.
                      static_cast <void>(PdhCollectQueryData(query . handle));
                      while (!stop . stop_requested())
                          {
                          wake . wait_for(lock, stop, std::chrono::seconds(1), [] { return false; });
                          if (stop . stop_requested())
                              break;
                          const bool collected = PdhCollectQueryData(query . handle) == ERROR_SUCCESS;
                          cpu_ . store(collected ? cpu_load(cpu) : -1);
                          gpu_ . store(collected ? gpu_load(gpu, adapter_name, buffer) : -1);
                          }
                      }
                 ) {}
    } // namespace tajs::platform
