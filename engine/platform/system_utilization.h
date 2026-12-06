#pragma once

#include <windows.h>

#include <atomic>
#include <optional>
#include <thread>

namespace tajs::platform
    {
    struct SystemLoad
        {
        int  cpu = -1;
        int  gpu = -1;
        bool operator==(SystemLoad const &) const = default;
        };

    class SystemUtilization
        {
        public:
            explicit   SystemUtilization(std::optional <LUID> adapter);
            SystemLoad latest() const { return {.cpu = cpu_ . load(), .gpu = gpu_ . load()}; }

        private:
            std::atomic <int> cpu_{-1}, gpu_{-1};
            std::jthread      worker_;
        };
    } // namespace tajs::platform
