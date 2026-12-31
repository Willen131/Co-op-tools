// Purpose: File actions with stable image/frame targets across modal UI.
// Entry: ViewerApp clipboard, PNG export, recycle, and open-file actions.
// Layer: L5 ui_host
// Thread: UI-Thread only; dialogs may dispatch viewer messages.
// Ownership: Snapshot shared_ptr and local Win32 operation payloads.
// License: GPL-3.0

#include "viewer_app.h"
#include "decoder_dispatch.h"
#include "decoder_wic.h"
#include "viewer_folder.h"
#include "viewer_file_io.h"

#include <commdlg.h>
#include <shellapi.h>

#include <algorithm>
#include <cstring>

namespace coop::viewer {
using ui_d2d::ResolveHudText;

bool ViewerApp::current_image_matches(const std::shared_ptr<DecodedImage>& target,
                                      std::wstring_view path, uint64_t generation) const noexcept {
    return !closing_ && !isLoading_ && target && image_ == target && activeGen_ == generation &&
           !path.empty() && target->path == path && pendingTargetPath_ == path;
}

void ViewerApp::copy_current_image() noexcept {
    if (!image_ || !image_->ok()) return;
    const size_t idx = (std::min)(animFrameIdx_, image_->frames.size() - 1u);
    show_toast(ResolveHudText(copy_frame_to_clipboard(hwnd_, image_->frames[idx]) ? "toast.viewer.copied" : "viewer.copy_failed"));
}

void ViewerApp::copy_current_path(const ClipboardOps& clipboard) noexcept {
    const auto target = image_;
    if (!target) return;

    // Prepare the Unicode payload completely before touching the clipboard.
    bool copied = false;
    const size_t cb = (target->path.size() + 1u) * sizeof(wchar_t);
    if (HGLOBAL g = clipboard.alloc(GMEM_MOVEABLE, cb)) {
        if (void* p = clipboard.lock(g)) {
            std::memcpy(p, target->path.c_str(), cb);
            GlobalUnlock(g);
            if (clipboard.open(hwnd_)) {
                copied = clipboard.empty() && clipboard.set(CF_UNICODETEXT, g) != nullptr;
                clipboard.close();
            }
        }
        // Only successful SetClipboardData transfers ownership to Windows.
        if (!copied) GlobalFree(g);
    }
    show_toast(ResolveHudText(copied ? "viewer.path_copied" : "common.failed"));
}

void ViewerApp::save_current_frame() noexcept {
    save_current_frame([](HWND owner, wchar_t* fileBuf, DWORD capacity) {
        OPENFILENAMEW ofn{};
        ofn.lStructSize = sizeof(ofn); ofn.hwndOwner = owner;
        ofn.lpstrFilter = L"PNG (*.png)\0*.png\0";
        ofn.lpstrFile = fileBuf; ofn.nMaxFile = capacity;
        ofn.lpstrDefExt = L"png"; ofn.Flags = OFN_OVERWRITEPROMPT | OFN_NOCHANGEDIR;
        return GetSaveFileNameW(&ofn) != FALSE;
    }, save_frame_as_png);
}

void ViewerApp::save_current_frame(const SaveDialog& dialog, const PngWriter& write) noexcept {
    const auto target = image_;
    if (!target || !target->ok()) return;
    const std::wstring path = target->path;
    const uint64_t generation = activeGen_;
    const size_t idx = (std::min)(animFrameIdx_, target->frames.size() - 1u);
    if (!current_image_matches(target, path, generation)) {
        show_toast(ResolveHudText("viewer.png_failed"));
        return;
    }

    wchar_t fileBuf[MAX_PATH] = L"frame.png";
    if (dialog(hwnd_, fileBuf, MAX_PATH)) {
        // The dialog pumps decode/animation messages. Cancel a different image,
        // but export the exact frame the user selected before opening it.
        if (!current_image_matches(target, path, generation)) {
            show_toast(ResolveHudText("viewer.png_failed"));
            return;
        }
        show_toast(ResolveHudText(write(fileBuf, target->frames[idx]) ? "viewer.png_saved" : "viewer.png_failed"));
    }
}

void ViewerApp::delete_current_to_recycle_bin() noexcept {
    delete_current_to_recycle_bin(coop::ui_d2d::ShowAcrylicConfirm,
        [](SHFILEOPSTRUCTW& op) { return SHFileOperationW(&op); }, probe_file_stamp);
}

void ViewerApp::delete_current_to_recycle_bin(const ConfirmDialog& confirm, const Recycler& recycle,
                                               const FileStampProbe& probe) noexcept {
    const auto target = image_;
    if (!target || opts_.smokeTest) return;
    const std::wstring path = target->path;
    const uint64_t generation = activeGen_;
    const auto stamp = target->fileStamp;
    const auto stillCurrent = [this, &target, &path, generation]() noexcept {
        return current_image_matches(target, path, generation);
    };
    const auto sameFile = [&]() {
        return stillCurrent() && stamp && probe(path) == stamp;
    };
    if (!sameFile()) {
        show_toast(ResolveHudText("common.failed"));
        return;
    }

    coop::ui_d2d::AcrylicConfirmRequest req{};
    req.ownerHwnd = hwnd_;
    req.title = ResolveHudText("viewer.recycle");
    req.message = ResolveHudText("viewer.recycle_body");
    req.details.push_back({ResolveHudText("viewer.file"), file_name_of(path)});
    req.confirmLabel = ResolveHudText("viewer.recycle");
    req.cancelLabel = ResolveHudText("common.cancel");
    req.destructive = true;
    req.cancelOnDeactivate = false;
    req.revalidateBeforeConfirm = sameFile;
    const auto result = confirm(req);
    if (result != coop::ui_d2d::AcrylicConfirmResult::Confirmed) {
        if (result == coop::ui_d2d::AcrylicConfirmResult::RevalidationFailed && !closing_)
            show_toast(ResolveHudText("common.failed"));
        return;
    }
    std::wstring doubleNull = path;
    doubleNull.push_back(L'\0'); doubleNull.push_back(L'\0');
    SHFILEOPSTRUCTW op{};
    op.hwnd = hwnd_; op.wFunc = FO_DELETE; op.pFrom = doubleNull.c_str();
    op.fFlags = FOF_ALLOWUNDO | FOF_SILENT | FOF_NOCONFIRMATION | FOF_WANTNUKEWARNING;
    // Recheck the viewer and disk identity after the dialog restores its owner.
    // Shell recycling is path-based, so this check narrows but cannot remove
    // the final race between metadata validation and the shell opening the path.
    if (!sameFile()) {
        if (!closing_) show_toast(ResolveHudText("common.failed"));
        return;
    }
    if (recycle(op) == 0 && !op.fAnyOperationsAborted && stillCurrent()) {
        // The shell operation can also dispatch messages. Do not displace an
        // image opened while the confirmed file was being recycled.
        const auto it = std::find(siblings_.begin(), siblings_.end(), path);
        if (siblings_.size() > 1u && it != siblings_.end()) {
            const auto next = (static_cast<size_t>(it - siblings_.begin()) + 1u) % siblings_.size();
            open_path(siblings_[next], true);
        } else {
            open_path(L"", true);
        }
    }
}

void ViewerApp::open_file_dialog() noexcept {
    wchar_t fileBuf[4096]{};
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn); ofn.hwndOwner = hwnd_;
    const auto filter = open_image_filter();
    ofn.lpstrFilter = filter.c_str();
    ofn.lpstrFile = fileBuf; ofn.nMaxFile = 4096;
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (GetOpenFileNameW(&ofn)) open_path(fileBuf, true);
}

} // namespace coop::viewer
