#include "engine/graphics/diagnostics/device_removed.h"
#include "engine/core/log.h"
#include "engine/core/diagnostics/diagnostics.h"
#include "engine/core/diagnostics/publication.h"

#include <dxgi.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstring>
#include <cwchar>
#include <format>
#include <stdexcept>
#include <string>

namespace tajs::graphics {
namespace {
using Microsoft::WRL::ComPtr;
constexpr unsigned breadcrumb_history_capacity = 65'536U;

std::string_view removal_reason(HRESULT reason) {
    switch (reason) {
        case DXGI_ERROR_DEVICE_HUNG:
            return "DXGI_ERROR_DEVICE_HUNG";
        case DXGI_ERROR_DEVICE_RESET:
            return "DXGI_ERROR_DEVICE_RESET";
        case DXGI_ERROR_DEVICE_REMOVED:
            return "DXGI_ERROR_DEVICE_REMOVED";
        case DXGI_ERROR_DRIVER_INTERNAL_ERROR:
            return "DXGI_ERROR_DRIVER_INTERNAL_ERROR";
        case DXGI_ERROR_INVALID_CALL:
            return "DXGI_ERROR_INVALID_CALL";
        case E_OUTOFMEMORY:
            return "E_OUTOFMEMORY";
        default:
            return "Unknown removal reason";
    }
}

std::string label(wchar_t const* wide, char const* narrow = nullptr) {
    // Limit driver-supplied names before conversion. Invalid UTF-8 in a
    // narrow name must not prevent the entire session from serializing.
    constexpr int limit = 128;
    wchar_t       converted[limit]{};
    int           count = 0;
    if (wide && *wide) {
        count = static_cast<int>(wcsnlen_s(wide, limit));
    } else if (narrow && *narrow) {
        count = MultiByteToWideChar(CP_UTF8, 0, narrow, static_cast<int>(strnlen_s(narrow, limit)), converted, limit);
        wide = converted;
    }
    if (!count) {
        return "unnamed";
    }
    char       utf8[limit * 3]{};
    auto const bytes = WideCharToMultiByte(CP_UTF8, 0, wide, count, utf8, sizeof(utf8), nullptr, nullptr);
    return bytes ? std::string(utf8, static_cast<std::size_t>(bytes)) : "unnamed";
}

template <typename Node> void append_breadcrumbs(std::string& report, Node const* head) {
    if (head == nullptr) {
        report += "\nDRED reported no command lists.";
    }
    for (unsigned i = 0U; i < 8U && head != nullptr; ++i) {
        auto const* node = head;
        head = node->pNext;
        report += std::format("\nDRED command list {} on {}:", label(node->pCommandListDebugNameW, node->pCommandListDebugNameA),
                              label(node->pCommandQueueDebugNameW, node->pCommandQueueDebugNameA));
        if (node->pLastBreadcrumbValue == nullptr) {
            report += std::format(" {} recorded operations.", node->BreadcrumbCount);
            continue;
        }
        auto const completed = std::min(*node->pLastBreadcrumbValue, node->BreadcrumbCount);
        report += std::format(" {}/{} operations completed.", completed, node->BreadcrumbCount);
        if (node->pCommandHistory != nullptr) {
            // DRED only retains the most recent operations when the history ring wraps.
            auto const first = node->BreadcrumbCount - std::min(node->BreadcrumbCount, breadcrumb_history_capacity);
            if (completed > first) {
                auto const operation = node->pCommandHistory[(completed - 1U) % breadcrumb_history_capacity];
                report += std::format(" Last completed operation ID: {}.", static_cast<unsigned>(operation));
            }
            if (completed >= first && completed < node->BreadcrumbCount) {
                auto const operation = node->pCommandHistory[completed % breadcrumb_history_capacity];
                report += std::format(" Next recorded operation ID: {}.", static_cast<unsigned>(operation));
            }
        }
        if constexpr (requires { node->pBreadcrumbContexts; }) {
            D3D12_DRED_BREADCRUMB_CONTEXT const* latest = nullptr;
            if (node->pBreadcrumbContexts != nullptr) {
                for (unsigned context = 0U; context < std::min(node->BreadcrumbContextsCount, breadcrumb_history_capacity); ++context) {
                    auto const& entry = node->pBreadcrumbContexts[context];
                    if (entry.BreadcrumbIndex <= completed && (latest == nullptr || latest->BreadcrumbIndex <= entry.BreadcrumbIndex)) {
                        latest = &entry;
                    }
                }
            }
            if (latest != nullptr) {
                report += std::format(" Last context: {}.", label(latest->pContextString));
            }
        }
    }
}

template <typename Node> void append_allocations(std::string& report, Node const* head, char const* lifetime) {
    for (unsigned i = 0U; i < 8U && head != nullptr; ++i) {
        auto const* node = head;
        head = node->pNext;
        report += std::format("\n  {} allocation {} (type {}).", lifetime, label(node->ObjectNameW, node->ObjectNameA),
                              static_cast<unsigned>(node->AllocationType));
    }
}

template <typename Breadcrumbs, typename PageFault>
void append_details(std::string& report, HRESULT const breadcrumb_status, Breadcrumbs const& breadcrumbs, HRESULT const fault_status,
                    PageFault const& fault) {
    if (SUCCEEDED(breadcrumb_status)) {
        append_breadcrumbs(report, breadcrumbs.pHeadAutoBreadcrumbNode);
    } else {
        report += std::format("\nDRED breadcrumb data unavailable (HRESULT 0x{:08X}).", static_cast<unsigned>(breadcrumb_status));
    }
    if (SUCCEEDED(fault_status) && fault.PageFaultVA != 0U) {
        report += std::format("\nDRED GPU page fault at virtual address 0x{:X}.", fault.PageFaultVA);
        append_allocations(report, fault.pHeadExistingAllocationNode, "Live");
        append_allocations(report, fault.pHeadRecentFreedAllocationNode, "Recently freed");
    } else if (FAILED(fault_status)) {
        report += std::format("\nDRED page-fault data unavailable (HRESULT 0x{:08X}).", static_cast<unsigned>(fault_status));
    } else {
        report += "\nDRED reported no GPU page fault.";
    }
}
} // namespace

DeviceRemovedError::DeviceRemovedError(HRESULT reason, std::string_view operation, std::string_view details)
    : std::runtime_error(std::format("{}: Graphics device removed. {} (HRESULT 0x{:08X}).{}", operation, removal_reason(reason),
                                     static_cast<unsigned>(reason), details)),
      reason_(reason) {}

void enable_device_removed_diagnostics() {
    DeviceDiagnosticsStatus status{.requested = graphics_diagnostics_options()};
    enable_device_removed_diagnostics(status);
}

void enable_device_removed_diagnostics(DeviceDiagnosticsStatus& status) {
    ComPtr<ID3D12DeviceRemovedExtendedDataSettings> settings;
    if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&settings)))) {
        settings->SetAutoBreadcrumbsEnablement(status.requested.dred_breadcrumbs ? D3D12_DRED_ENABLEMENT_FORCED_ON
                                                                                 : D3D12_DRED_ENABLEMENT_FORCED_OFF);
        settings->SetPageFaultEnablement(status.requested.dred_page_faults ? D3D12_DRED_ENABLEMENT_FORCED_ON
                                                                           : D3D12_DRED_ENABLEMENT_FORCED_OFF);
        status.dred_breadcrumbs = status.requested.dred_breadcrumbs;
        status.dred_page_faults = status.requested.dred_page_faults;
        ComPtr<ID3D12DeviceRemovedExtendedDataSettings1> contexts;
        if (SUCCEEDED(settings.As(&contexts))) {
            contexts->SetBreadcrumbContextEnablement(status.requested.dred_contexts ? D3D12_DRED_ENABLEMENT_FORCED_ON
                                                                                    : D3D12_DRED_ENABLEMENT_FORCED_OFF);
            status.dred_contexts = status.requested.dred_contexts;
        }
    }
}

void check_device_removed(ID3D12Device& device, char const* operation) {
    auto const reason = device.GetDeviceRemovedReason();
    if (SUCCEEDED(reason)) {
        return;
    }
    std::string                              details;
    ComPtr<ID3D12DeviceRemovedExtendedData1> modern;
    if (SUCCEEDED(device.QueryInterface(IID_PPV_ARGS(&modern)))) {
        D3D12_DRED_AUTO_BREADCRUMBS_OUTPUT1 breadcrumbs{};
        D3D12_DRED_PAGE_FAULT_OUTPUT1       fault{};
        auto const                          breadcrumb_status = modern->GetAutoBreadcrumbsOutput1(&breadcrumbs);
        auto const                          fault_status = modern->GetPageFaultAllocationOutput1(&fault);
        append_details(details, breadcrumb_status, breadcrumbs, fault_status, fault);
    } else {
        ComPtr<ID3D12DeviceRemovedExtendedData> basic;
        if (SUCCEEDED(device.QueryInterface(IID_PPV_ARGS(&basic)))) {
            D3D12_DRED_AUTO_BREADCRUMBS_OUTPUT breadcrumbs{};
            D3D12_DRED_PAGE_FAULT_OUTPUT       fault{};
            auto const                         breadcrumb_status = basic->GetAutoBreadcrumbsOutput(&breadcrumbs);
            auto const                         fault_status = basic->GetPageFaultAllocationOutput(&fault);
            append_details(details, breadcrumb_status, breadcrumbs, fault_status, fault);
        } else {
            details += "\nDevice Removed Extended Data is unavailable.";
        }
    }
    try {
        details += diagnostics::recorder().publication_failure().report();
    } catch (...) {
        // Recovery diagnostics must never replace the original device error.
    }
    DeviceRemovedError const error(reason, operation, details);
    std::string_view const   report(error.what());
    core::log(core::LogLevel::Error, "gpu", report);
    // Keep every DRED line in the bounded diagnostic stream, including its
    // correlation ID, rather than truncating the entire report into one event.
    auto const failure_id = diagnostics::next_id();
    for (std::size_t offset = 0; offset < report.size();) {
        auto const end = report.find('\n', offset);
        auto       event = diagnostics::make_event(diagnostics::EventKind::Diagnostic, diagnostics::Category::Device, "GPU.DeviceRemoved",
                                                   report.substr(offset, end - offset));
        event.related_id = failure_id;
        event.status = diagnostics::Status::Error;
        event.payload[0] = static_cast<std::uint32_t>(reason);
        static_cast<void>(diagnostics::record(event));
        if (end == std::string::npos)
            break;
        offset = end + 1;
    }
    throw error;
}
} // namespace tajs::graphics
