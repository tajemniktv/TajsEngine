#include "engine/graphics/diagnostics/device_removed.h"
#include "engine/core/log.h"

#include <wrl/client.h>

#include <algorithm>
#include <format>
#include <stdexcept>
#include <string>

namespace tajs::graphics
    {
    namespace
        {
        using Microsoft::WRL::ComPtr;
        constexpr unsigned breadcrumb_history_capacity = 65'536U;

        std::string label(wchar_t const * wide, char const * narrow = nullptr)
            {
            if (wide != nullptr && *wide != L'\0')
                {
                constexpr UINT utf8_code_page = static_cast <UINT>(CP_UTF8);
                if (int const bytes = WideCharToMultiByte(utf8_code_page, 0U, wide, -1, nullptr, 0, nullptr, nullptr); bytes > 0)
                    {
                    std::string result(static_cast <std::size_t>(bytes), '\0');
                    if (WideCharToMultiByte(utf8_code_page, 0U, wide, -1, result . data(), bytes, nullptr, nullptr) == bytes)
                        {
                        result . pop_back();
                        return result;
                        }
                    }
                }
            return narrow != nullptr && *narrow != '\0' ? narrow : "unnamed";
            }

        template <typename Node> void append_breadcrumbs(std::string & report, Node const * head)
            {
            if (head == nullptr)
                {
                report += "\nDRED reported no command lists.";
                }
            for (unsigned i = 0U; i < 8U && head != nullptr; ++i)
                {
                auto const * node = head;
                head = node -> pNext;
                report += std::format(
                                      "\nDRED command list {} on {}:",
                                      label(node -> pCommandListDebugNameW, node -> pCommandListDebugNameA),
                                      label(node -> pCommandQueueDebugNameW, node -> pCommandQueueDebugNameA)
                                     );
                if (node -> pLastBreadcrumbValue == nullptr)
                    {
                    report += std::format(" {} recorded operations.", node -> BreadcrumbCount);
                    continue;
                    }
                auto const completed = std::min(*node -> pLastBreadcrumbValue, node -> BreadcrumbCount);
                report               += std::format(" {}/{} operations completed.", completed, node -> BreadcrumbCount);
                if (node -> pCommandHistory != nullptr)
                    {
                    // DRED only retains the most recent operations when the history ring wraps.
                    auto const first = node -> BreadcrumbCount - std::min(node -> BreadcrumbCount, breadcrumb_history_capacity);
                    if (completed > first)
                        {
                        auto const operation = node -> pCommandHistory[(completed - 1U) % breadcrumb_history_capacity];
                        report               += std::format(" Last completed operation ID: {}.", static_cast <unsigned>(operation));
                        }
                    if (completed >= first && completed < node -> BreadcrumbCount)
                        {
                        auto const operation = node -> pCommandHistory[completed % breadcrumb_history_capacity];
                        report               += std::format(" Next recorded operation ID: {}.", static_cast <unsigned>(operation));
                        }
                    }
                if constexpr (requires { node -> pBreadcrumbContexts; })
                    {
                    D3D12_DRED_BREADCRUMB_CONTEXT const * latest = nullptr;
                    if (node -> pBreadcrumbContexts != nullptr)
                        {
                        for (unsigned context = 0U; context < std::min(node -> BreadcrumbContextsCount, breadcrumb_history_capacity); ++
                             context)
                            {
                            auto const & entry = node -> pBreadcrumbContexts[context];
                            if (entry . BreadcrumbIndex <= completed && (latest == nullptr || latest -> BreadcrumbIndex <= entry . BreadcrumbIndex))
                                {
                                latest = &entry;
                                }
                            }
                        }
                    if (latest != nullptr)
                        {
                        report += std::format(" Last context: {}.", label(latest -> pContextString));
                        }
                    }
                }
            }

        template <typename Node> void append_allocations(std::string & report, Node const * head, char const * lifetime)
            {
            for (unsigned i = 0U; i < 8U && head != nullptr; ++i)
                {
                auto const * node = head;
                head = node -> pNext;
                report += std::format(
                                      "\n  {} allocation {} (type {}).",
                                      lifetime,
                                      label(node -> ObjectNameW, node -> ObjectNameA),
                                      static_cast <unsigned>(node -> AllocationType)
                                     );
                }
            }

        template <typename Breadcrumbs, typename PageFault> void append_details(
                std::string &       report,
                HRESULT const       breadcrumb_status,
                Breadcrumbs const & breadcrumbs,
                HRESULT const       fault_status,
                PageFault const &   fault
                )
            {
            if (SUCCEEDED(breadcrumb_status))
                {
                append_breadcrumbs(report, breadcrumbs . pHeadAutoBreadcrumbNode);
                }
            else
                {
                report += std::format("\nDRED breadcrumb data unavailable (HRESULT 0x{:08X}).", static_cast <unsigned>(breadcrumb_status));
                }
            if (SUCCEEDED(fault_status) && fault . PageFaultVA != 0U)
                {
                report += std::format("\nDRED GPU page fault at virtual address 0x{:X}.", fault . PageFaultVA);
                append_allocations(report, fault . pHeadExistingAllocationNode, "Live");
                append_allocations(report, fault . pHeadRecentFreedAllocationNode, "Recently freed");
                }
            else if (FAILED(fault_status))
                {
                report += std::format("\nDRED page-fault data unavailable (HRESULT 0x{:08X}).", static_cast <unsigned>(fault_status));
                }
            else
                {
                report += "\nDRED reported no GPU page fault.";
                }
            }
        } // namespace

    void enable_device_removed_diagnostics()
        {
        ComPtr <ID3D12DeviceRemovedExtendedDataSettings> settings;
        if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&settings))))
            {
            settings -> SetAutoBreadcrumbsEnablement(D3D12_DRED_ENABLEMENT_FORCED_ON);
            settings -> SetPageFaultEnablement(D3D12_DRED_ENABLEMENT_FORCED_ON);
            ComPtr <ID3D12DeviceRemovedExtendedDataSettings1> contexts;
            if (SUCCEEDED(settings . As(&contexts)))
                {
                contexts -> SetBreadcrumbContextEnablement(D3D12_DRED_ENABLEMENT_FORCED_ON);
                }
            }
        }

    void check_device_removed(ID3D12Device & device, char const * operation)
        {
        auto const reason = device . GetDeviceRemovedReason();
        if (SUCCEEDED(reason))
            {
            return;
            }
        std::string report = std::format("{}: Graphics device removed (HRESULT 0x{:08X}).", operation, static_cast <unsigned>(reason));
        ComPtr <ID3D12DeviceRemovedExtendedData1> modern;
        if (SUCCEEDED(device . QueryInterface(IID_PPV_ARGS(&modern))))
            {
            D3D12_DRED_AUTO_BREADCRUMBS_OUTPUT1 breadcrumbs{};
            D3D12_DRED_PAGE_FAULT_OUTPUT1       fault{};
            auto const                          breadcrumb_status = modern -> GetAutoBreadcrumbsOutput1(&breadcrumbs);
            auto const                          fault_status      = modern -> GetPageFaultAllocationOutput1(&fault);
            append_details(report, breadcrumb_status, breadcrumbs, fault_status, fault);
            }
        else
            {
            ComPtr <ID3D12DeviceRemovedExtendedData> basic;
            if (SUCCEEDED(device . QueryInterface(IID_PPV_ARGS(&basic))))
                {
                D3D12_DRED_AUTO_BREADCRUMBS_OUTPUT breadcrumbs{};
                D3D12_DRED_PAGE_FAULT_OUTPUT       fault{};
                auto const                         breadcrumb_status = basic -> GetAutoBreadcrumbsOutput(&breadcrumbs);
                auto const                         fault_status      = basic -> GetPageFaultAllocationOutput(&fault);
                append_details(report, breadcrumb_status, breadcrumbs, fault_status, fault);
                }
            else
                {
                report += "\nDevice Removed Extended Data is unavailable.";
                }
            }
        core::log(core::LogLevel::Error, "gpu", report);
        throw std::runtime_error(report);
        }
    } // namespace tajs::graphics
