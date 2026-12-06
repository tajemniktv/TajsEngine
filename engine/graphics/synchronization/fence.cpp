#include "engine/graphics/synchronization/fence.h"

#include "engine/graphics/d3d12/device.h"
#include "engine/graphics/diagnostics/device_removed.h"

#include <stdexcept>

namespace tajs::graphics
    {
    Fence::Fence(ID3D12Device & device) : device_(device)
        {
        check(device_ . CreateFence(0U, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence_)), "Create graphics fence");
        event_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (event_ == nullptr)
            {
            check(HRESULT_FROM_WIN32(GetLastError()), "Create fence event");
            }
        }

    Fence::~Fence()
        {
        static_cast <void>(CloseHandle(event_));
        }

    std::uint64_t Fence::signal(ID3D12CommandQueue & queue)
        {
        auto const    next_value = value_ + 1U;
        if (HRESULT const signal = queue . Signal(fence_ . Get(), next_value); FAILED(signal))
            {
            check_device_removed(device_, "Signal graphics fence");
            check(signal, "Signal graphics fence");
            }
        value_ = next_value;
        return value_;
        }

    std::uint64_t Fence::completed() const
        {
        auto const value = fence_ -> GetCompletedValue();
        if (value == UINT64_MAX)
            {
            check_device_removed(device_, "Check graphics fence");
            }
        return value;
        }

    void Fence::wait(std::uint64_t const value)
        {
        if (completed() >= value)
            {
            return;
            }
        if (HRESULT const set_event = fence_ -> SetEventOnCompletion(value, event_); FAILED(set_event))
            {
            check_device_removed(device_, "Set fence completion event");
            check(set_event, "Set fence completion event");
            }

        auto const deadline = GetTickCount64() + 30'000U;
        auto now = GetTickCount64();
        while (now < deadline)
            {
            DWORD const wait_result = WaitForSingleObject(event_, static_cast <DWORD>(deadline - now));
            DWORD const wait_error  = wait_result == WAIT_FAILED ? GetLastError() : static_cast <DWORD>(ERROR_SUCCESS);
            // A stale event from a previous timeout or device removal can wake the wait early.
            auto const  observed    = completed();
            check_device_removed(device_, "Wait for graphics fence");
            if (wait_result == WAIT_FAILED)
                {
                check(HRESULT_FROM_WIN32(wait_error), "Wait for graphics fence");
                }
            if (observed >= value)
                {
                return;
                }
            if (wait_result != static_cast <DWORD>(WAIT_OBJECT_0))
                {
                break;
                }
            now = GetTickCount64();
            }
        throw std::runtime_error("The GPU did not complete the submitted frame.");
        }
    } // namespace tajs::graphics
