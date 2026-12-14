#pragma once

#include "engine/platform/wic_apartment.h"
#include "engine/platform/window.h"

#include <shlobj.h>
#include <wrl/client.h>

namespace tajs::platform {
// Optional feedback for long, indivisible operations. Failure to create shell
// UI must never prevent the caller from collecting a completed transaction.
class OperationProgress {
public:
    OperationProgress(Window const& owner, wchar_t const* title, bool cancellable) {
        if (SUCCEEDED(CoCreateInstance(CLSID_ProgressDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog_)))) {
            dialog_->SetTitle(title);
            if (cancellable)
                dialog_->SetCancelMsg(L"Finishing the current group…", nullptr);
            dialog_->StartProgressDialog(owner.handle(), nullptr,
                                         PROGDLG_MARQUEEPROGRESS | (cancellable ? 0U : PROGDLG_NOCANCEL) | PROGDLG_NOTIME, nullptr);
        }
    }
    void detail(std::wstring const& text) {
        if (dialog_)
            dialog_->SetLine(1, text.c_str(), FALSE, nullptr);
    }
    bool cancelled() const { return dialog_ && dialog_->HasUserCancelled(); }
    ~OperationProgress() {
        if (dialog_)
            dialog_->StopProgressDialog();
    }

private:
    WicApartment                            apartment_{"Cannot initialize progress dialog."};
    Microsoft::WRL::ComPtr<IProgressDialog> dialog_;
};
} // namespace tajs::platform
