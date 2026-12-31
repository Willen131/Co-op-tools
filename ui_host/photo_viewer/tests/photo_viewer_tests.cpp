// Purpose: Comprehensive C++20 unit and subprocess tests for PhotoViewer.
// Entry: main.
// Layer: L5 ui_host
// Thread: main thread test runner; spawns isolated viewer subprocesses.
// Ownership: writes only to temp sandbox directory and cleans up on exit.
// License: GPL-3.0

#include <windows.h>
#include <coop/foundation.h>
#include <coop/ui_d2d/Acrylic.h>
#include <coop/ui_d2d/DynamicPillLayout.h>
#include <coop/ui_d2d/ThemeTokens.h>
#include <dwrite.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

#include "decoder_common.h"
#include "decoder_dispatch.h"
#include "decoder_extra.h"
#include "decoder_psd.h"
#include "decoder_wic.h"
#include "viewer_app.h"
#include "viewer_cache.h"
#include "viewer_constants.h"
#include "viewer_folder.h"
#include "viewer_file_io.h"
#include "viewer_ipc.h"
#include "viewer_math.h"
#include "viewer_l10n_tests.h"
#include "viewer_png_security_tests.h"

#if defined(COOP_PV_HAS_ZLIB)
#include <zlib.h>
#endif

namespace fs = std::filesystem;
using namespace coop::viewer;

namespace {

int gPass = 0, gFail = 0;

void check(bool cond, const char* name) {
    if (cond) { ++gPass; }
    else { ++gFail; std::cerr << "[FAIL] " << name << "\n"; }
}

void write_bytes(const fs::path& p, const std::vector<uint8_t>& b) {
    std::ofstream ofs(p, std::ios::binary | std::ios::trunc);
    ofs.write(reinterpret_cast<const char*>(b.data()), static_cast<std::streamsize>(b.size()));
}

void append_be16(std::vector<uint8_t>& v, uint16_t x) {
    v.push_back(uint8_t(x >> 8)); v.push_back(uint8_t(x & 0xFF));
}
void append_be32(std::vector<uint8_t>& v, uint32_t x) {
    v.push_back(uint8_t(x >> 24)); v.push_back(uint8_t((x >> 16) & 0xFF));
    v.push_back(uint8_t((x >> 8) & 0xFF)); v.push_back(uint8_t(x & 0xFF));
}
void append_le16(std::vector<uint8_t>& v, uint16_t x) {
    v.push_back(uint8_t(x & 0xFF)); v.push_back(uint8_t(x >> 8));
}
void append_le32(std::vector<uint8_t>& v, uint32_t x) {
    v.push_back(uint8_t(x & 0xFF)); v.push_back(uint8_t((x >> 8) & 0xFF));
    v.push_back(uint8_t((x >> 16) & 0xFF)); v.push_back(uint8_t(x >> 24));
}

std::vector<uint8_t> make_synthetic_bmp(uint32_t w, uint32_t h) {
    const uint32_t stride = ((w * 24u + 31u) / 32u) * 4u;
    std::vector<uint8_t> b;
    b.push_back('B'); b.push_back('M');
    append_le32(b, 54u + stride * h);
    append_le32(b, 0u);
    append_le32(b, 54u);
    append_le32(b, 40u);
    append_le32(b, w);
    append_le32(b, h);
    append_le16(b, 1u);
    append_le16(b, 24u);
    append_le32(b, 0u);
    append_le32(b, stride * h);
    append_le32(b, 2835u); append_le32(b, 2835u);
    append_le32(b, 0u); append_le32(b, 0u);
    b.resize(54u + stride * h, 0x80u);
    return b;
}

int run_subprocess(const std::wstring& exe, const std::wstring& args) {
    std::wstring cmd = L"\"" + exe + L"\" " + args;
    STARTUPINFOW si{}; si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE,
                        CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) return -1;
    coop::foundation::UniqueHandle hProc(pi.hProcess), hThr(pi.hThread);
    const DWORD wait = WaitForSingleObject(hProc.get(), 15000);
    if (wait != WAIT_OBJECT_0) { TerminateProcess(hProc.get(), 99); return -2; }
    DWORD ec = 99;
    GetExitCodeProcess(hProc.get(), &ec);
    return static_cast<int>(ec);
}

} // namespace

namespace coop::viewer {
struct ViewerAppTests {
    // The dialog/clipboard callbacks stand in for the OS only. All state
    // selection, revalidation, ordering and user feedback are ViewerApp code.
    struct ClipboardFixture {
        inline static bool openOk = true, emptyOk = true, setOk = true;
        inline static int opens = 0, empties = 0, sets = 0, closes = 0;
        inline static std::wstring written;
        static BOOL WINAPI open(HWND) { ++opens; return openOk; }
        static BOOL WINAPI empty() { ++empties; return emptyOk; }
        static BOOL WINAPI close() { ++closes; return TRUE; }
        static HANDLE WINAPI set(UINT format, HANDLE data) {
            ++sets;
            if (!setOk || format != CF_UNICODETEXT) return nullptr;
            const auto* p = static_cast<const wchar_t*>(GlobalLock(data));
            if (!p) return nullptr;
            written = p;
            GlobalUnlock(data);
            GlobalFree(data); // The fake successful OS call consumes ownership.
            return reinterpret_cast<HANDLE>(static_cast<uintptr_t>(1));
        }
        static HGLOBAL WINAPI alloc_fail(UINT, SIZE_T) { return nullptr; }
        static LPVOID WINAPI lock_fail(HGLOBAL) { return nullptr; }
        static void reset() {
            openOk = emptyOk = setOk = true;
            opens = empties = sets = closes = 0;
            written.clear();
        }
    };

    static void modal_actions() {
        using coop::ui_d2d::AcrylicConfirmRequest;
        using coop::ui_d2d::AcrylicConfirmResult;
        ViewerOptions opts{};
        opts.explicitMode = true;
        ViewerApp app(opts);
        auto a = std::make_shared<DecodedImage>();
        a->path = L"A.png";
        a->width = a->height = 1;
        a->frames = {{1, 1, 17, {0, 0, 0, 255}}, {1, 1, 33, {255, 255, 255, 255}}};
        const FileStamp shownStamp{1, {7}, 32, 12345};
        a->fileStamp = shownStamp;
        auto b = std::make_shared<DecodedImage>(*a);
        b->path = L"B.png";
        std::optional<FileStamp> presentStamp = shownStamp;
        const auto probe = [&](std::wstring_view path) -> std::optional<FileStamp> {
            if (path == a->path) return presentStamp;
            return std::nullopt;
        };
        const auto reset = [&] {
            a->fileStamp = presentStamp = shownStamp;
            app.image_ = a;
            app.pendingTargetPath_ = a->path;
            ++app.activeGen_;
            app.animFrameIdx_ = 0;
            app.toastText_.clear();
        };

        // The confirm callback may pump exactly the same viewer state changes as
        // a decode completion or slideshow advance while the request is open.
        const auto confirm_recycle = [&](const ViewerApp::ConfirmDialog& confirm, const ViewerApp::Recycler& effect) {
            app.delete_current_to_recycle_bin(confirm, effect, probe);
        };
        int deletes = 0;
        std::wstring recyclePath;
        FILEOP_FLAGS recycleFlags = 0;
        const auto recycle = [&](SHFILEOPSTRUCTW& op) {
            ++deletes;
            recyclePath = op.pFrom;
            recycleFlags = op.fFlags;
            return 1; // Simulated shell failure; no file effect or navigation.
        };
        reset();
        confirm_recycle([&](const AcrylicConfirmRequest& req) {
            check(req.details.size() == 1 && req.details[0].value == a->path,
                  "Recycle confirm describes displayed file A");
            app.image_ = b;
            app.pendingTargetPath_ = b->path;
            ++app.activeGen_;
            check(req.revalidateBeforeConfirm && !req.revalidateBeforeConfirm(),
                  "Recycle confirm rejects changed image");
            // Simulate a stale Confirmed result despite the changed image.
            return AcrylicConfirmResult::Confirmed;
        }, recycle);
        check(deletes == 0, "Recycle never targets newly displayed B after confirming A");

        reset(); deletes = 0;
        confirm_recycle([&](const AcrylicConfirmRequest&) {
            app.image_.reset(); // A decode failure can clear the displayed image.
            return AcrylicConfirmResult::Confirmed;
        }, recycle);
        check(deletes == 0, "Recycle safely cancels when a modal decode failure clears image");

        reset(); deletes = 0;
        confirm_recycle([&](const AcrylicConfirmRequest&) {
            // Even a cached navigation away and back can leave the same pointer.
            ++app.activeGen_;
            return AcrylicConfirmResult::Confirmed;
        }, recycle);
        check(deletes == 0, "Recycle rejects changed navigation generation for same image");

        reset(); deletes = 0;
        app.pendingTargetPath_ = b->path; // Async navigation started, A still displayed.
        app.isLoading_ = true;
        confirm_recycle([](const AcrylicConfirmRequest&) {
            return AcrylicConfirmResult::Confirmed;
        }, recycle);
        check(deletes == 0, "Recycle does not use stale displayed image during pending navigation");
        app.isLoading_ = false;

        reset(); deletes = 0;
        confirm_recycle([](const AcrylicConfirmRequest&) {
            return AcrylicConfirmResult::Cancelled;
        }, recycle);
        check(deletes == 0, "Recycle cancellation has no file effect");
        confirm_recycle([](const AcrylicConfirmRequest&) {
            return AcrylicConfirmResult::Confirmed;
        }, recycle);
        check(deletes == 1 && recyclePath == a->path, "Unchanged confirmed recycle targets exactly A");
        check((recycleFlags & (FOF_ALLOWUNDO | FOF_WANTNUKEWARNING)) ==
                  (FOF_ALLOWUNDO | FOF_WANTNUKEWARNING),
              "Recycle must request a second warning when the volume cannot recycle the file");

        reset();
        const auto abortGeneration = app.activeGen_;
        confirm_recycle([](const AcrylicConfirmRequest&) {
            return AcrylicConfirmResult::Confirmed;
        }, [](SHFILEOPSTRUCTW& op) {
            op.fAnyOperationsAborted = TRUE; // User refuses permanent deletion warning.
            return 0;
        });
        check(app.image_ == a && app.activeGen_ == abortGeneration,
              "Cancelled shell warning does not advance or close the current image");

        reset();
        const auto nextGeneration = app.activeGen_ + 1;
        confirm_recycle([](const AcrylicConfirmRequest&) {
            return AcrylicConfirmResult::Confirmed;
        }, [&](SHFILEOPSTRUCTW& op) {
            check(op.wFunc == FO_DELETE && std::wstring_view(op.pFrom) == a->path,
                  "Recycle shell receives only confirmed path");
            app.image_ = b;
            app.pendingTargetPath_ = b->path;
            ++app.activeGen_;
            return 0;
        });
        check(app.image_ == b && app.activeGen_ == nextGeneration,
              "Recycle shell completion does not override a newly navigated image");

        const auto yes = [](const AcrylicConfirmRequest&) { return AcrylicConfirmResult::Confirmed; };
        reset(); deletes = 0;
        presentStamp->fileId[0] = 8;
        int confirms = 0;
        confirm_recycle([&](const AcrylicConfirmRequest&) {
            ++confirms;
            return AcrylicConfirmResult::Confirmed;
        }, recycle);
        check(confirms == 0 && deletes == 0,
              "Recycle rejects externally replaced path before showing confirmation");

        reset(); deletes = 0;
        confirm_recycle([&](const AcrylicConfirmRequest& req) {
            presentStamp->fileId[0] = 8; // Same viewer image/path/gen; different disk file.
            check(req.revalidateBeforeConfirm && !req.revalidateBeforeConfirm(),
                  "Recycle confirm rejects same-path replacement on disk");
            return AcrylicConfirmResult::Confirmed;
        }, recycle);
        check(deletes == 0, "Recycle does not delete externally replaced same-path file");

        reset(); deletes = 0;
        confirm_recycle([&](const AcrylicConfirmRequest& req) {
            check(req.revalidateBeforeConfirm && req.revalidateBeforeConfirm(),
                  "Unchanged disk identity permits initial confirmation");
            presentStamp->volumeSerial = 2;
            return AcrylicConfirmResult::Confirmed;
        }, recycle);
        check(deletes == 0, "Recycle rechecks volume identity after modal confirmation returns");

        reset(); deletes = 0;
        presentStamp->size += 1;
        confirm_recycle(yes, recycle);
        check(deletes == 0, "Recycle rejects file size change since decoding");

        reset(); deletes = 0;
        presentStamp->lastWrite += 1;
        confirm_recycle(yes, recycle);
        check(deletes == 0, "Recycle rejects last-write change since decoding");

        reset(); deletes = 0;
        a->fileStamp.reset();
        confirm_recycle(yes, recycle);
        check(deletes == 0, "Recycle fails closed without a decoded file identity");

        reset(); deletes = 0;
        presentStamp.reset();
        confirm_recycle(yes, recycle);
        check(deletes == 0, "Recycle fails closed when file probe rejects directory, reparse, or missing path");

        reset();
        const auto beforeRecycle = app.activeGen_;
        confirm_recycle(yes, [&](SHFILEOPSTRUCTW&) {
            presentStamp.reset(); // Simulate confirmed file gone after shell succeeds.
            return 0;
        });
        check(app.activeGen_ != beforeRecycle && app.pendingTargetPath_.empty(),
              "Successful recycle advances the viewer despite disappearance of deleted file");

        reset();
        int saves = 0;
        uint32_t savedDelay = 0;
        const auto writer = [&](std::wstring_view, const ImageFrame& frame) {
            ++saves;
            savedDelay = frame.delayMs;
            return true;
        };
        app.save_current_frame([&](HWND, wchar_t*, DWORD) {
            app.animFrameIdx_ = 1; // Timer-driven GIF advances in save dialog.
            return true;
        }, writer);
        check(saves == 1 && savedDelay == 17, "Save writes frame selected before dialog, not later GIF frame");

        reset(); saves = 0;
        app.save_current_frame([&](HWND, wchar_t*, DWORD) {
            app.image_ = b;
            app.pendingTargetPath_ = b->path;
            ++app.activeGen_;
            return true;
        }, writer);
        check(saves == 0, "Save cancels if navigation changes image during dialog");

        reset(); saves = 0;
        app.save_current_frame([&](HWND, wchar_t*, DWORD) {
            app.image_.reset();
            return true;
        }, writer);
        check(saves == 0, "Save safely cancels when a modal decode failure clears image");

        reset(); saves = 0;
        app.save_current_frame([&](HWND, wchar_t*, DWORD) {
            ++app.activeGen_;
            return true;
        }, writer);
        check(saves == 0, "Save cancels if navigation generation changes");

        // Fake only the clipboard APIs; actual allocation/locking stays in process.
        using F = ClipboardFixture;
        ViewerApp::ClipboardOps clip{};
        clip.open = F::open;
        clip.empty = F::empty;
        clip.set = F::set;
        clip.close = F::close;
        const auto success = coop::ui_d2d::ResolveHudText("viewer.path_copied");
        const auto failure = coop::ui_d2d::ResolveHudText("common.failed");
        reset(); F::reset();
        auto failing = clip;
        failing.alloc = F::alloc_fail;
        app.copy_current_path(failing);
        check(F::empties == 0 && F::sets == 0 && app.toastText_ == failure,
              "Copy path allocation failure preserves clipboard and reports failure");

        reset(); F::reset();
        failing = clip;
        failing.lock = F::lock_fail;
        app.copy_current_path(failing);
        check(F::empties == 0 && F::sets == 0 && app.toastText_ == failure,
              "Copy path lock failure preserves clipboard and reports failure");

        reset(); F::reset();
        F::openOk = false;
        app.copy_current_path(clip);
        check(F::empties == 0 && F::sets == 0 && F::closes == 0 && app.toastText_ == failure,
              "Copy path OpenClipboard failure reports failure without clearing");

        reset(); F::reset();
        F::emptyOk = false;
        app.copy_current_path(clip);
        check(F::sets == 0 && F::closes == 1 && app.toastText_ == failure,
              "Copy path EmptyClipboard failure skips SetClipboardData and reports failure");

        reset(); F::reset();
        F::setOk = false;
        app.copy_current_path(clip);
        check(F::sets == 1 && F::closes == 1 && app.toastText_ == failure,
              "Copy path SetClipboardData failure does not report success");

        reset(); F::reset();
        app.copy_current_path(clip);
        check(F::opens == 1 && F::empties == 1 && F::sets == 1 && F::closes == 1 &&
              F::written == a->path && app.toastText_ == success,
              "Successful path copy writes actual Unicode path and reports success");
    }

    static void viewport(ViewerApp& app, HWND sink) {
        app.dpi_ = 144;
        app.viewW_ = 800.0f;
        app.viewH_ = 600.0f;
        app.panX_ = app.targetPanX_ = 20.0f;
        app.panY_ = app.targetPanY_ = -15.0f;
        app.zoom_ = app.targetZoom_ = 1.25f;
        const auto tick = [&] {
            app.lastTick_ = ViewerApp::Clock::now() - std::chrono::milliseconds(16);
            app.on_vsync();
        };
        const auto wheel = [&](short delta, POINT cursor, float x, float y) {
            const float px = (x - 400.0f - app.panX_) / app.zoom_;
            const float py = (y - 300.0f - app.panY_) / app.zoom_;
            const auto anchored = [&](float z, float dx, float dy) {
                return std::fabs(400.0f + dx + px * z - x) < 0.001f &&
                       std::fabs(300.0f + dy + py * z - y) < 0.001f;
            };
            app.handle_wheel(delta, cursor);
            check(anchored(app.targetZoom_, app.targetPanX_, app.targetPanY_),
                  "Noncentral 150% DPI cursor stays on same image pixel at target");
            tick();
            check(anchored(app.zoom_, app.panX_, app.panY_),
                  "Noncentral cursor stays anchored during interpolation");
        };
        wheel(120, {840, 345}, 560.0f, 230.0f);
        check(app.zoom_ > 1.25f && app.zoom_ < app.targetZoom_, "Wheel zoom animates");
        app.isSlideshow_ = true;
        wheel(-240, {420, 510}, 280.0f, 340.0f);
        check(std::fabs(app.targetZoom_ - 1.25f / kZoomStepFactor) < 0.0001f,
              "Wheel accumulates multiple detents while changing anchors");
        app.isSlideshow_ = false;
        app.fit_image_to_view(true);
        app.handle_wheel(3600, {1170, 870});
        check(app.targetZoom_ == kMaxZoom &&
              std::fabs(app.targetPanX_) < 400.0f + 200.0f * kMaxZoom &&
              std::fabs(app.targetPanY_) < 300.0f + 100.0f * kMaxZoom,
              "Zooming over blank margins cannot move the image offscreen");
        app.fit_image_to_view(true);

        app.dragging_ = true;
        app.dragLast_ = {600, 450};
        app.dragSample_ = ViewerApp::Clock::now() - std::chrono::milliseconds(16);
        app.trackingMouse_ = true;
        app.handle_msg(sink, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(630, 450));
        const float speed = app.velocityX_;
        app.handle_msg(sink, WM_LBUTTONUP, 0, MAKELPARAM(630, 450));
        tick();
        check(app.panX_ > 20.0f && app.velocityX_ > 0.0f && app.velocityX_ < speed,
              "Drag release coasts with diminishing speed");
        for (int i = 0; i < 100 && app.animActive_; ++i) tick();
        check(!app.animActive_ && app.velocityX_ == 0.0f, "Coasting settles and stops requesting frames");
        app.trackingMouse_ = false;
        app.dpi_ = 96;
        app.viewW_ = 960.0f;
        app.viewH_ = 640.0f;
        app.fit_image_to_view(true);
    }

    static void navigation(const fs::path& dir) {
        ViewerOptions opts{};
        opts.explicitMode = true;
        ViewerApp app(opts);
        for (int i=0;i<100;++i) {
            app.siblings_.push_back(std::to_wstring(i));
            app.thumbs_.emplace(app.siblings_.back(),nullptr);
        }
        app.request_thumbs_around(50);
        check(app.thumbs_.size()==21 && app.thumbs_.contains(L"50"),"bounded thumbnail window");
        app.siblings_.clear(); app.thumbs_.clear();
        HWND sink = CreateWindowExW(0, L"STATIC", L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, nullptr, nullptr);
        check(sink != nullptr, "Create isolated decode notification window");
        if (!sink) return;
        app.pool_.set_notify_hwnd(sink);
        const auto path = normalize_full_path((dir / L"wide.bmp").wstring());
        write_bytes(path, make_synthetic_bmp(400, 200));
        auto cached = std::make_shared<DecodedImage>(decode_image_file(path));
        const auto diskStamp = probe_file_stamp(path);
        check(diskStamp.has_value() && cached->fileStamp == diskStamp,
              "Stable decoded regular file retains matching disk identity");
        check(!probe_file_stamp(dir.wstring()), "File identity probe rejects directory");
        app.pool_.put_cached(path, cached, false);
        for (auto file : {L"sample.bmp", L"no_such.png"}) {
            app.open_path((dir / file).wstring(), false);
            const auto old = app.activeGen_;
            check(app.isLoading_, "Cache miss activates loading indicator");
            // Defer dispatch until after a cache hit, even if the worker already finished.
            MSG msg{};
            const auto until = GetTickCount64() + 5000;
            while (!PeekMessageW(&msg, sink, kMsgDecodeDone, kMsgDecodeDone, PM_REMOVE) &&
                   GetTickCount64() < until) Sleep(1);
            check(msg.message == kMsgDecodeDone, "Worker queued completion");
            app.open_path(path, false);
            check(!app.isLoading_, "Cache hit clears loading indicator");
            check(app.image_ == cached && app.activeGen_ > old, "Cache hit supersedes previous decode");
            app.handle_msg(sink, kMsgDecodeDone, 0, 0);
            check(app.image_ == cached && app.errorTitle_.empty(), "Queued success/error cannot replace cache hit");
        }
        // Live appearance message updates all 4 theme combinations.
        for (auto acc : {coop::ui_d2d::ThemeAccent::Clay, coop::ui_d2d::ThemeAccent::Blue}) {
            for (auto md : {coop::ui_d2d::ResolvedThemeMode::Light, coop::ui_d2d::ResolvedThemeMode::Dark}) {
                coop::ui_d2d::AppearanceState st{};
                st.accent = acc;
                st.mode = (md == coop::ui_d2d::ResolvedThemeMode::Dark)
                    ? coop::ui_d2d::ThemeMode::Dark : coop::ui_d2d::ThemeMode::Light;
                st.resolvedMode = md;
                st.language = "zh";
                (void)coop::ui_d2d::PublishAppearance(st);
                app.handle_msg(sink, kMsgAppearanceChanged, 0, 0);
                check(app.accent_ == acc && app.mode_ == md, "kMsgAppearanceChanged syncs 4-theme state");
            }
        }
        app.open_path(path, false);
        viewport(app, sink);
        for (int turns : {0, 1, -1, 2, 3}) {
            app.targetRotDeg_ = 90.0f * turns;
            app.execute_action(ToolbarAction::FitToWidth);
            const float width = turns % 2 ? 200.0f : 400.0f;
            check(std::fabs(app.targetZoom_ * width - app.viewW_ * kFitMarginRatio) < 0.001f,
                  "Fit width follows target rotation");
        }

        // Cache hit must reset panorama mode and keep animated images ticking.
        app.isPanorama_ = true;
        auto animImg = std::make_shared<DecodedImage>(*cached);
        animImg->path = normalize_full_path((dir / L"anim_hit.bmp").wstring());
        animImg->isAnimated = true;
        animImg->frames.push_back(animImg->frames[0]);
        animImg->frames[0].delayMs = 50;
        animImg->frames[1].delayMs = 50;
        app.pool_.put_cached(animImg->path, animImg, false);
        app.nextAnimFrame_ = {};
        app.animPlaying_ = false;
        app.open_path(animImg->path, false);
        check(!app.isPanorama_ && app.animPlaying_ && app.nextAnimFrame_.time_since_epoch().count() > 0,
              "Cache hit resets panorama and schedules animation wake");

        // WM_DPICHANGED without WM_SIZE must recompute DIP viewport and guard zero DPI.
        // SetWindowPos sizes the outer window. A message-only STATIC can still
        // have non-client borders, so use its actual pixel viewport as the oracle.
        RECT pixels{};
        check(SetWindowPos(sink, nullptr, 0, 0, 960, 540, SWP_NOZORDER | SWP_NOACTIVATE) &&
              GetClientRect(sink, &pixels) && pixels.right > 0 && pixels.bottom > 0,
              "DPI fixture has a nonempty client area");
        app.dpi_ = 96;
        app.viewW_ = static_cast<float>(pixels.right);
        app.viewH_ = static_cast<float>(pixels.bottom);
        app.handle_msg(sink, WM_DPICHANGED, MAKEWPARAM(192, 192), 0);
        check(app.dpi_ == 192 && std::fabs(app.viewW_ - pixels.right * 0.5f) < 0.01f &&
              std::fabs(app.viewH_ - pixels.bottom * 0.5f) < 0.01f,
              "WM_DPICHANGED recomputes DIP viewport without WM_SIZE");
        app.handle_msg(sink, WM_DPICHANGED, 0, 0);
        check(app.dpi_ == 96 && app.viewW_ == static_cast<float>(pixels.right) &&
              app.viewH_ == static_cast<float>(pixels.bottom),
              "WM_DPICHANGED guards zero DPI");

        // Rapid navigation must cancel stale preload jobs before they evict current cache entries.
        std::vector<std::wstring> burst;
        for (int i = 0; i < 6; ++i) {
            auto p = normalize_full_path((dir / (L"burst_" + std::to_wstring(i) + L".bmp")).wstring());
            write_bytes(p, make_synthetic_bmp(16, 16));
            burst.push_back(p);
        }
        ViewerDecodePool cancelPool;
        for (int i = 0; i < 5; ++i) {
            (void)cancelPool.begin_navigation();
            cancelPool.request_image(static_cast<size_t>(i), burst[i], true, false);
            cancelPool.request_image(static_cast<size_t>(i + 1), burst[i + 1], false, false);
        }
        const auto finalGen = cancelPool.begin_navigation();
        cancelPool.request_image(5, burst[5], true, false);
        DecodeResultMsg got{};
        const auto deadline = GetTickCount64() + 5000;
        while (!cancelPool.pop_image_result(got) && GetTickCount64() < deadline) Sleep(1);
        check(got.generation == finalGen && got.path == burst[5], "Rapid switch delivers only latest generation");
        check(cancelPool.get_cached(burst[0]) == nullptr, "Cancelled stale burst preload does not pollute cache");
        cancelPool.stop();

        // Minimize suspends wakeups and restore shifts slideshow deadline without instant skip.
        app.image_ = animImg;
        app.animPlaying_ = true;
        app.animFrameIdx_ = 0;
        app.isSlideshow_ = true;
        app.siblings_ = {animImg->path, path};
        app.currentIdx_ = 0;
        app.nextAnimFrame_ = ViewerApp::Clock::now() - std::chrono::milliseconds(100);
        app.nextSlide_ = ViewerApp::Clock::now() - std::chrono::milliseconds(100);
        app.handle_msg(sink, WM_SIZE, SIZE_MINIMIZED, 0);
        check(app.is_suspended(), "SIZE_MINIMIZED activates suspended state");
        app.on_wake();
        check(app.animFrameIdx_ == 0 && app.currentIdx_ == 0,
              "Suspended on_wake advances neither animation nor slideshow");
        app.handle_msg(sink, WM_SIZE, SIZE_RESTORED, MAKELPARAM(800, 600));
        check(!app.is_suspended() && app.nextSlide_ > ViewerApp::Clock::now(),
              "SIZE_RESTORED resumes with phase-shifted slideshow deadline");
        app.isSlideshow_ = false;
        app.siblings_.clear();

        // Oversize (>36MiB) image must not persist in LRU cache or prevImage_ on switch.
        auto giant = std::make_shared<DecodedImage>(*cached);
        giant->path = normalize_full_path((dir / L"giant_over_36mb.bmp").wstring());
        giant->frames[0].bgraPremul.assign(kMaxDecodeCacheBytes + 4096u, 0xFFu);
        app.pool_.put_cached(giant->path, giant, false);
        check(app.pool_.image_cache_bytes() <= kMaxDecodeCacheBytes &&
              app.pool_.get_cached(giant->path) == nullptr,
              "Oversize >36MiB image is excluded from long-term LRU cache");
        std::weak_ptr<DecodedImage> weakGiant = giant;
        app.pool_.put_cached(path, cached, false);
        app.prevImage_ = giant;
        app.image_ = std::move(giant);
        app.open_path(path, false);
        check(app.prevImage_ == nullptr && weakGiant.expired(),
              "Cache hit clears prevImage_ and releases oversize image immediately");

        app.pool_.stop();
        DestroyWindow(sink);
    }
};
} // namespace coop::viewer

static void test_extra_and_psd(const fs::path& dir) {
    // 1. QOI 2x2 RGBA
    std::vector<uint8_t> qoi = {'q', 'o', 'i', 'f'};
    append_be32(qoi, 2); append_be32(qoi, 2);
    qoi.insert(qoi.end(), {4, 0, 0xFF, 240, 100, 50, 200, 0xC2, 0, 0, 0, 0, 0, 0, 0, 1});
    const auto qoiP = dir / L"tiny.qoi"; write_bytes(qoiP, qoi);
    auto qr = decode_image_file(qoiP.wstring());
    check(qr.ok() && qr.width == 2 && qr.height == 2 && qr.hasAlpha, "QOI 2x2 RGBA decode");

    // 2. TGA 2x2 raw 32-bit + RLE + bottom-up flip
    std::vector<uint8_t> tga(18, 0);
    tga[2] = 2; append_le16(tga, 0); tga.resize(12);
    append_le16(tga, 2); append_le16(tga, 2); tga.push_back(32); tga.push_back(0x28);
    for (int i = 0; i < 4; ++i) tga.insert(tga.end(), {20, 120, 250, 255});
    const auto tgaP = dir / L"tiny.tga"; write_bytes(tgaP, tga);
    auto tr = decode_image_file(tgaP.wstring());
    check(tr.ok() && tr.width == 2 && tr.height == 2 && !tr.hasAlpha, "TGA 2x2 raw decode");

    // 3. PPM P6 2x2 & PGM P5 2x2 & PBM P4 8x1
    std::vector<uint8_t> ppm = {'P','6','\n','2',' ','2','\n','2','5','5','\n',255,0,0,0,255,0,0,0,255,255,255,255};
    const auto ppmP = dir / L"tiny.ppm"; write_bytes(ppmP, ppm);
    auto pr = decode_image_file(ppmP.wstring());
    check(pr.ok() && pr.width == 2 && pr.height == 2, "PPM P6 2x2 decode");

    // 4. BMP 8x6 saved + exported to PNG + reloaded via WIC
    const auto bmpP = dir / L"sample.bmp"; write_bytes(bmpP, make_synthetic_bmp(8, 6));
    auto br = decode_image_file(bmpP.wstring());
    check(br.ok() && br.width == 8 && br.height == 6, "BMP 8x6 decode");
    auto dib = make_synthetic_bmp(7, 3);
    dib.erase(dib.begin(), dib.begin() + sizeof(BITMAPFILEHEADER));
    const auto dibP = dir / L"packed.dib";
    write_bytes(dibP, dib);
    const auto packed = decode_image_file(dibP.wstring());
    check(packed.ok() && packed.width == 7 && packed.height == 3 && packed.fileSizeBytes == dib.size() &&
          packed.frames[0].bgraPremul[0] == 128, "Packed BI_RGB DIB with row padding");
    dib.pop_back();
    write_bytes(dibP, dib);
    check(!decode_image_file(dibP.wstring()).ok(), "Reject truncated DIB");
    BITMAPINFOHEADER info{};
    info.biSize = sizeof(info);
    info.biWidth = 2;
    info.biHeight = 1;
    info.biPlanes = 1;
    info.biBitCount = 32;
    dib.resize(sizeof(info));
    std::memcpy(dib.data(), &info, sizeof(info));
    dib.insert(dib.end(), {10,20,30,0, 1,2,3,0});
    write_bytes(dibP, dib);
    const auto dib32 = decode_image_file(dibP.wstring());
    check(dib32.ok() && dib32.frames[0].bgraPremul == std::vector<uint8_t>{10,20,30,255, 1,2,3,255},
          "32-bit BI_RGB DIB reserved byte stays opaque");
    const auto pngP = dir / L"exported.png";
    check(br.ok() && save_frame_as_png(pngP.wstring(), br.frames[0]), "WIC export PNG");
    auto pgr = decode_image_file(pngP.wstring());
    check(pgr.ok() && pgr.width == 8 && pgr.height == 6, "PNG reload via WIC");
    ImageFrame alpha{};
    alpha.width = 2;
    alpha.height = 2;
    alpha.bgraPremul = {32,64,128,128, 0,0,0,0, 1,0,1,1, 30,70,80,255};
    const auto original = alpha.bgraPremul;
    const auto transparent = (dir / L"alpha.png").wstring();
    check(save_frame_as_png(transparent, alpha) && alpha.bgraPremul == original, "Save immutable PBGRA");
    const auto roundtrip = decode_image_file(transparent);
    check(roundtrip.ok() && roundtrip.frames[0].bgraPremul == original, "PNG preserves premultiplied colors");

    // 5. PSD v1 32x24 RGB 8-bit, 3 layers, PackBits RLE (compression=1)
    std::vector<uint8_t> psd = {'8','B','P','S'};
    append_be16(psd, 1); psd.insert(psd.end(), 6, 0);
    append_be16(psd, 3); append_be32(psd, 24); append_be32(psd, 32);
    append_be16(psd, 8); append_be16(psd, 3);
    append_be32(psd, 0); append_be32(psd, 0);
    append_be32(psd, 6); append_be32(psd, 2); append_be16(psd, 3);
    append_be16(psd, 1);
    for (int i = 0; i < 3 * 24; ++i) append_be16(psd, 2);
    const uint8_t chVals[3] = {230, 90, 45};
    for (int c = 0; c < 3; ++c) for (int y = 0; y < 24; ++y) { psd.push_back(uint8_t(int8_t(-31))); psd.push_back(chVals[c]); }
    const auto psdP = dir / L"poster.psd"; write_bytes(psdP, psd);
    auto psdr = decode_image_file(psdP.wstring());
    check(psdr.ok() && psdr.width == 32 && psdr.height == 24 && psdr.layerCount == 3 && !psdr.isSnapshotFallback,
          "PSD PackBits RLE 32x24 RGB 3 layers");

    // 6. PSD with unsupported/empty ZIP section falls back to 0x040C RawRGB thumbnail
    std::vector<uint8_t> psdZ = {'8','B','P','S'};
    append_be16(psdZ, 1); psdZ.insert(psdZ.end(), 6, 0);
    append_be16(psdZ, 3); append_be32(psdZ, 100); append_be32(psdZ, 200);
    append_be16(psdZ, 8); append_be16(psdZ, 3); append_be32(psdZ, 0);
    std::vector<uint8_t> res = {'8','B','I','M'};
    append_be16(res, 0x040C); append_be16(res, 0); append_be32(res, 28 + 48);
    append_be32(res, 0); append_be32(res, 4); append_be32(res, 4); append_be32(res, 12);
    append_be32(res, 48); append_be32(res, 48); append_be16(res, 24); append_be16(res, 1);
    res.insert(res.end(), 48, 180);
    append_be32(psdZ, static_cast<uint32_t>(res.size()));
    psdZ.insert(psdZ.end(), res.begin(), res.end());
    append_be32(psdZ, 0); append_be16(psdZ, 2);
    const auto psdZP = dir / L"zip_fb.psd"; write_bytes(psdZP, psdZ);
    auto psdZr = decode_image_file(psdZP.wstring());
    check(psdZr.ok() && psdZr.isSnapshotFallback && psdZr.width == 4 && psdZr.height == 4,
          "PSD ZIP fallback to 0x040C RawRGB");

    // 7. SVG & SVGZ hardware D2D rasterization
    const std::string svgStr = R"(<svg xmlns="http://www.w3.org/2000/svg" width="64" height="64" viewBox="0 0 64 64"><circle cx="32" cy="32" r="24" fill="#C96442"/></svg>)";
    std::vector<uint8_t> svgB(svgStr.begin(), svgStr.end());
    const auto svgP = dir / L"circle.svg"; write_bytes(svgP, svgB);
    auto svgr = decode_image_file(svgP.wstring());
    check(svgr.ok() && svgr.isVector && svgr.width > 0 && svgr.height > 0, "SVG D2D vector decode");
#if defined(COOP_PV_HAS_ZLIB)
    std::vector<uint8_t> gz(svgB.size() + 128u);
    z_stream zs{};
    if (deflateInit2(&zs, Z_DEFAULT_COMPRESSION, Z_DEFLATED, 15 + 16, 8, Z_DEFAULT_STRATEGY) == Z_OK) {
        zs.next_in = svgB.data(); zs.avail_in = static_cast<uInt>(svgB.size());
        zs.next_out = gz.data(); zs.avail_out = static_cast<uInt>(gz.size());
        deflate(&zs, Z_FINISH); gz.resize(zs.total_out); deflateEnd(&zs);
        const auto svgzP = dir / L"circle.svgz"; write_bytes(svgzP, gz);
        auto svgzr = decode_image_file(svgzP.wstring());
        check(svgzr.ok() && svgzr.isVector, "SVGZ gzip inflate + D2D decode");
    }
#endif
}

static void test_rgb_dds_and_psd_samples(const fs::path& dir) {
    // Legacy DDS, one BGR pixel plus one padding byte per row.
    std::vector<uint8_t> dds{'D','D','S',' '};
    for (uint32_t field : {124u, 0x100fu, 2u, 1u, 4u}) append_le32(dds, field);
    dds.resize(76);
    for (uint32_t field : {32u, 0x40u, 0u, 24u, 0xff0000u, 0xff00u, 0xffu, 0u, 0x1000u})
        append_le32(dds, field);
    dds.resize(128);
    dds.insert(dds.end(), {3, 2, 1, 99, 6, 5, 4, 99});
    const auto path = dir / L"padded.dds";
    write_bytes(path, dds);
    auto image = decode_image_file(path.wstring(), false);
    check(image.ok() && image.decoderUsed == "native-dds-rgb" &&
          image.frames[0].bgraPremul == std::vector<uint8_t>{3,2,1,255,6,5,4,255}, "DDS BGR padded rows");
    dds[80] = 0x41; dds[88] = 32; dds[107] = 255;
    dds[131] = 0; dds[135] = 128;
    write_bytes(path, dds);
    image = decode_image_file(path.wstring(), false);
    check(image.ok() && image.frames[0].bgraPremul == std::vector<uint8_t>{0,0,0,0,3,3,2,128},
          "DDS alpha premultiplication");
    dds.pop_back();
    write_bytes(path, dds);
    check(decode_image_file(path.wstring(), false).error == DecodeErrorCode::TruncatedData, "DDS truncated row");
    dds[20] = 1;
    write_bytes(path, dds);
    check(!decode_image_file(path.wstring(), false).ok(), "DDS pitch smaller than row");

    // Two grayscale samples in a single scanline.
    std::vector<uint8_t> psd{'8','B','P','S',0,1};
    psd.resize(12);
    append_be16(psd, 1); append_be32(psd, 1); append_be32(psd, 2);
    append_be16(psd, 32); append_be16(psd, 1);
    psd.resize(40);
    append_be32(psd, 0x3f000000); append_be32(psd, 0x7fc00000); // 0.5, NaN
    auto decode = [&] { return decode_psd_bytes(L"gray.psd", psd.size(), psd, false); };
    image = decode();
    check(image.ok() && !image.isSnapshotFallback &&
          image.frames[0].bgraPremul == std::vector<uint8_t>{188,188,188,255,0,0,0,255}, "PSD float SDR and NaN");
    psd.pop_back();
    check(!decode().ok(), "PSD truncated float");
    psd.resize(40); psd[23] = 8; psd[39] = 1;
    psd.insert(psd.end(), {0,2,1,9});
    check(!decode().ok(), "PSD short PackBits literal");
#if defined(COOP_PV_HAS_ZLIB)
    const auto predict = [&](uint8_t depth, const std::vector<uint8_t>& data) {
        psd.resize(40); psd[23] = depth; psd[39] = 3;
        uLongf size = compressBound(static_cast<uLong>(data.size()));
        psd.resize(40 + size);
        check(compress(psd.data() + 40, &size, data.data(), static_cast<uLong>(data.size())) == Z_OK,
              "Compress ZIP prediction fixture");
        psd.resize(40 + size);
        return decode();
    };
    image = predict(16, {0x12,0xff,0x01,0x01});
    check(image.ok() && image.frames[0].bgraPremul == std::vector<uint8_t>{18,18,18,255,20,20,20,255},
          "PSD big-endian 16-bit prediction with carry");
    image = predict(32, {0x3f,0,0xc1,0x80,0x80,0,0,0}); // 0.5 and 1.0, byte planes
    check(image.ok() && image.frames[0].bgraPremul == std::vector<uint8_t>{188,188,188,255,255,255,255,255},
          "PSD float ZIP byte planes");

    // 4-channel RGB+extra ZIP PSD (layerCount >= 0 so needCh=3 < channels=4) must still inflate cleanly.
    std::vector<uint8_t> psd4{'8','B','P','S',0,1};
    psd4.resize(12);
    append_be16(psd4, 4); append_be32(psd4, 1); append_be32(psd4, 2);
    append_be16(psd4, 8); append_be16(psd4, 3);
    psd4.resize(40);
    psd4[39] = 2; // ZIP without prediction
    const std::vector<uint8_t> planes4 = {200, 100, 50, 60, 10, 20, 255, 255};
    uLongf zlen = compressBound(static_cast<uLong>(planes4.size()));
    psd4.resize(40 + zlen);
    check(compress(psd4.data() + 40, &zlen, planes4.data(), static_cast<uLong>(planes4.size())) == Z_OK,
          "Compress 4ch ZIP PSD");
    psd4.resize(40 + zlen);
    image = decode_psd_bytes(L"rgb4_zip.psd", psd4.size(), psd4, false);
    check(image.ok() && !image.isSnapshotFallback && image.frames[0].bgraPremul[2] == 200,
          "PSD 4-channel ZIP decodes when needCh < channels");
#endif
}

static void test_corrupt_and_fallbacks(const fs::path& dir) {
    // Empty file
    const auto emptyP = dir / L"empty.png"; write_bytes(emptyP, {});
    check(decode_image_file(emptyP.wstring()).error == DecodeErrorCode::EmptyFile, "Reject 0-byte file");

    // Non-existent file
    check(decode_image_file((dir / L"no_such.png").wstring()).error == DecodeErrorCode::FileNotFound, "Reject missing file");

    // Dimension validator bombs
    check(validate_image_dimensions(0, 100) == DecodeErrorCode::ZeroDimensions, "Reject zero dims");
    check(validate_image_dimensions(200000, 10) == DecodeErrorCode::DimensionsTooLarge, "Reject >131072 side");
    check(validate_image_dimensions(20000, 20000) == DecodeErrorCode::DimensionsTooLarge, "Reject >134MP");
    check(validate_image_dimensions(1080, 30000) == DecodeErrorCode::None, "Allow tall screenshot 1080x30000");

    // Malformed TGA giant dims bomb
    std::vector<uint8_t> badTga(24, 0);
    badTga[2] = 2; badTga[12] = 0x10; badTga[13] = 0x27; badTga[14] = 0x10; badTga[15] = 0x27; badTga[16] = 32;
    const auto badTgaP = dir / L"bad.tga"; write_bytes(badTgaP, badTga);
    check(decode_image_file(badTgaP.wstring()).error == DecodeErrorCode::TruncatedData, "Reject TGA raw bomb");
    badTga[2] = 10; write_bytes(badTgaP, badTga);
    check(decode_image_file(badTgaP.wstring()).error == DecodeErrorCode::TruncatedData, "Reject TGA RLE bomb");

    // Malformed PPM giant dims & truncated
    const auto badPpmP = dir / L"bad.ppm";
    write_bytes(badPpmP, {'P','6','\n','5','0','0','0','0',' ','5','0','0','0','0','\n','2','5','5','\n','A','B','C'});
    check(decode_image_file(badPpmP.wstring()).error == DecodeErrorCode::DimensionsTooLarge, "Reject PPM dims bomb");
    write_bytes(badPpmP, {'P','6','\n','4','0','0','0',' ','4','0','0','0','\n','2','5','5','\n','A','B','C'});
    check(decode_image_file(badPpmP.wstring()).error == DecodeErrorCode::TruncatedData, "Reject PPM truncated bomb");

    // Corrupt QOI
    std::vector<uint8_t> badQoi = {'q','o','i','f'};
    append_be32(badQoi, 5000); append_be32(badQoi, 5000); badQoi.insert(badQoi.end(), 12, 0); badQoi[12] = 4;
    const auto badQoiP = dir / L"bad.qoi"; write_bytes(badQoiP, badQoi);
    check(decode_image_file(badQoiP.wstring()).error == DecodeErrorCode::TruncatedData, "Reject QOI bomb");

    // Truncated small QOI (only 1 pixel encoded for 4x4) and truncated TGA RLE must fail with TruncatedData.
    std::vector<uint8_t> shortQoi = {'q','o','i','f'};
    append_be32(shortQoi, 4); append_be32(shortQoi, 4);
    shortQoi.insert(shortQoi.end(), {4, 0, 0xFF, 10, 20, 30, 255, 0, 0, 0, 0, 0, 0, 0, 1});
    check(decode_qoi_bytes(L"short.qoi", shortQoi.size(), shortQoi).error == DecodeErrorCode::TruncatedData,
          "Reject truncated small QOI stream");
    std::vector<uint8_t> shortRleTga(18, 0);
    shortRleTga[2] = 10; shortRleTga[12] = 4; shortRleTga[14] = 4; shortRleTga[16] = 24;
    shortRleTga.insert(shortRleTga.end(), {0x80, 10, 20, 30}); // only 1 of 16 pixels
    check(decode_tga_bytes(L"short_rle.tga", shortRleTga.size(), shortRleTga).error == DecodeErrorCode::TruncatedData,
          "Reject truncated TGA RLE stream");
    const std::string shortP3 = "P3\n2 2\n255\n255 0 0 0 255 0 0 0 255\n"; // only 3 of 4 pixels
    check(decode_pnm_bytes(L"short.ppm", shortP3.size(),
          {reinterpret_cast<const uint8_t*>(shortP3.data()), shortP3.size()}).error == DecodeErrorCode::TruncatedData,
          "Reject truncated P3 ASCII PPM");
    const std::vector<uint8_t> crlfP6 = {'P','6','\r','\n','1',' ','1','\r','\n','2','5','5','\r','\n', 10, 20, 30};
    auto crlfImg = decode_pnm_bytes(L"crlf.ppm", crlfP6.size(), crlfP6);
    check(crlfImg.ok() && crlfImg.frames[0].bgraPremul == std::vector<uint8_t>{30, 20, 10, 255},
          "P6 PPM with CRLF header terminator keeps RGB alignment");

    // Malformed BMP with 32-bit hdrSize wraparound (14 + 0xFFFFFFF2 == 0) must be rejected.
    std::vector<uint8_t> wrapBmp = make_synthetic_bmp(2, 2);
    wrapBmp[14] = 0xF2; wrapBmp[15] = 0xFF; wrapBmp[16] = 0xFF; wrapBmp[17] = 0xFF;
    check(decode_bmp_bytes(L"wrap.bmp", wrapBmp.size(), wrapBmp).error == DecodeErrorCode::InvalidHeader,
          "Reject BMP 32-bit hdrSize wraparound");
    // Unsafe Win32 device / GLOBALROOT paths must fail closed in resolve_safe_disk_path & decode.
    std::wstring resolvedSafe;
    check(!resolve_safe_disk_path(LR"(\\.\pipe\CoopTools.Bad)", resolvedSafe) &&
          !resolve_safe_disk_path(LR"(\\?\GLOBALROOT\Device\HarddiskVolume1\x.png)", resolvedSafe) &&
          !decode_image_file(LR"(\\.\pipe\CoopTools.Bad)", false).ok(),
          "Reject Win32 device and GLOBALROOT paths");
    // Invalid SVG XML
    const auto badSvgP = dir / L"bad.svg";
    write_bytes(badSvgP, {'n','o','t',' ','s','v','g',' ','d','a','t','a'});
    check(decode_image_file(badSvgP.wstring()).error == DecodeErrorCode::SvgParseFailed, "Reject invalid SVG");

    // Corrupt PSD with bad magic / truncated PackBits
    const auto badPsdP = dir / L"bad.psd";
    write_bytes(badPsdP, {'8','B','P','S',0,1,0,0,0,0,0,0,0,3,0,0,0,4,0,0,0,4,0,8,0,3});
    check(!decode_image_file(badPsdP.wstring()).ok(), "Reject truncated PSD");

    // Fake HEIC / RAW triggering MissingCodec fallback (no embedded JPEG)
    const auto fakeRaw = dir / L"corrupt_or_nocodec.cr2";
    write_bytes(fakeRaw, {'I','I',0x2A,0x00,0x08,0,0,0,'f','a','k','e','r','a','w','d','a','t','a'});
    auto rr = decode_image_file(fakeRaw.wstring(), false);
    check(!rr.ok() && (rr.error == DecodeErrorCode::MissingCodec || rr.error == DecodeErrorCode::WicFailed),
          "Gracefully fail fake RAW without crash");

    // Fake CR2 WITH valid embedded JPEG preview (encode synthetic BMP via WIC to JPEG in memory, then wrap)
    std::vector<uint8_t> embeddedJpg;
    {
        auto bmpImg = decode_image_file((dir / L"sample.bmp").wstring());
        if (bmpImg.ok()) {
            const auto tmpJpg = dir / L"tmp_emb.jpg";
            Microsoft::WRL::ComPtr<IWICImagingFactory> fac;
            if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&fac))) && fac) {
                Microsoft::WRL::ComPtr<IWICStream> strm;
                Microsoft::WRL::ComPtr<IWICBitmapEncoder> enc;
                Microsoft::WRL::ComPtr<IWICBitmapFrameEncode> fe;
                if (SUCCEEDED(fac->CreateStream(&strm)) && SUCCEEDED(strm->InitializeFromFilename(tmpJpg.c_str(), GENERIC_WRITE)) &&
                    SUCCEEDED(fac->CreateEncoder(GUID_ContainerFormatJpeg, nullptr, &enc)) &&
                    SUCCEEDED(enc->Initialize(strm.Get(), WICBitmapEncoderNoCache)) &&
                    SUCCEEDED(enc->CreateNewFrame(&fe, nullptr)) && SUCCEEDED(fe->Initialize(nullptr)) &&
                    SUCCEEDED(fe->SetSize(8, 6))) {
                    WICPixelFormatGUID pf = GUID_WICPixelFormat24bppBGR;
                    if (SUCCEEDED(fe->SetPixelFormat(&pf))) {
                        std::vector<uint8_t> bgr(8 * 6 * 3, 160);
                        (void)fe->WritePixels(6, 24, static_cast<UINT>(bgr.size()), bgr.data());
                        (void)fe->Commit(); (void)enc->Commit();
                    }
                }
            }
            std::ifstream ifs(tmpJpg, std::ios::binary);
            embeddedJpg.assign(std::istreambuf_iterator<char>(ifs), std::istreambuf_iterator<char>());
        }
    }
    check(embeddedJpg.size() > 64, "WIC encoded the RAW preview fixture");
    if (embeddedJpg.size() > 64) {
        std::vector<uint8_t> rawWithJpg = {'I','I',0x2A,0x00,0x08,0,0,0,'C','R',0x02,0x00,0,0,0,0};
        rawWithJpg.insert(rawWithJpg.end(), embeddedJpg.begin(), embeddedJpg.end());
        const auto cr2Ok = dir / L"rescued.cr2";
        write_bytes(cr2Ok, rawWithJpg);
        auto rescued = decode_image_file(cr2Ok.wstring(), false);
        check(rescued.ok() && rescued.isSnapshotFallback && rescued.width == 8 && rescued.height == 6,
              "RAW missing-codec rescues embedded JPEG preview");
        // A broken SOI before the working preview must not hide later candidates.
        rawWithJpg.insert(rawWithJpg.begin() + 16, {0xff,0xd8,0xff,0xe0,0,1,0xff,0xd9});
        write_bytes(cr2Ok, rawWithJpg);
        rescued = decode_image_file(cr2Ok.wstring(), false);
        check(rescued.ok() && rescued.isSnapshotFallback && rescued.width == 8 && rescued.height == 6,
              "RAW skips broken embedded JPEG before valid preview");
    }

    // PSB v2 PackBits RLE (8-byte layer length, 4-byte row count table)
    std::vector<uint8_t> psb = {'8','B','P','S'};
    append_be16(psb, 2); psb.insert(psb.end(), 6, 0);
    append_be16(psb, 3); append_be32(psb, 4); append_be32(psb, 8);
    append_be16(psb, 8); append_be16(psb, 3);
    append_be32(psb, 0); append_be32(psb, 0);
    append_be32(psb, 0); append_be32(psb, 0); // 8-byte layer mask len = 0
    append_be16(psb, 1); // PackBits
    for (int i = 0; i < 3 * 4; ++i) append_be32(psb, 2);
    for (int c = 0; c < 3; ++c) for (int y = 0; y < 4; ++y) { psb.push_back(uint8_t(int8_t(-7))); psb.push_back(uint8_t(80 + c * 50)); }
    const auto psbP = dir / L"large.psb"; write_bytes(psbP, psb);
    auto psbr = decode_image_file(psbP.wstring());
    check(psbr.ok() && psbr.width == 8 && psbr.height == 4 && psbr.formatLabel == "PSB", "PSB v2 PackBits decode");

    // PSD Raw Grayscale (comp=0, colorMode=1)
    std::vector<uint8_t> psdg = {'8','B','P','S'};
    append_be16(psdg, 1); psdg.insert(psdg.end(), 6, 0);
    append_be16(psdg, 1); append_be32(psdg, 4); append_be32(psdg, 4);
    append_be16(psdg, 8); append_be16(psdg, 1);
    append_be32(psdg, 0); append_be32(psdg, 0); append_be32(psdg, 0);
    append_be16(psdg, 0); // Raw
    psdg.insert(psdg.end(), 16, 128);
    const auto psdgP = dir / L"gray.psd"; write_bytes(psdgP, psdg);
    auto psdgr = decode_image_file(psdgP.wstring());
    check(psdgr.ok() && psdgr.width == 4 && psdgr.height == 4, "PSD Raw Grayscale decode");

    // PSD 0x0409 BGR thumbnail fallback
    std::vector<uint8_t> psdb = {'8','B','P','S'};
    append_be16(psdb, 1); psdb.insert(psdb.end(), 6, 0);
    append_be16(psdb, 3); append_be32(psdb, 16); append_be32(psdb, 16);
    append_be16(psdb, 8); append_be16(psdb, 3); append_be32(psdb, 0);
    std::vector<uint8_t> rb = {'8','B','I','M'};
    append_be16(rb, 0x0409); append_be16(rb, 0); append_be32(rb, 28 + 12);
    append_be32(rb, 0); append_be32(rb, 2); append_be32(rb, 2); append_be32(rb, 6);
    append_be32(rb, 12); append_be32(rb, 12); append_be16(rb, 24); append_be16(rb, 1);
    rb.insert(rb.end(), 12, 200);
    append_be32(psdb, static_cast<uint32_t>(rb.size())); psdb.insert(psdb.end(), rb.begin(), rb.end());
    append_be32(psdb, 0); append_be16(psdb, 99);
    const auto psdbP = dir / L"bgr_fb.psd"; write_bytes(psdbP, psdb);
    auto psdbr = decode_image_file(psdbP.wstring());
    check(psdbr.ok() && psdbr.isSnapshotFallback && psdbr.decoderUsed == "psd-res-0409-rawbgr", "PSD 0x0409 BGR fallback");

    // LRU decode cache eviction cap (max 3 entries)
    ViewerDecodePool pool;
    for (int i = 0; i < 5; ++i) {
        auto im = std::make_shared<DecodedImage>(decode_image_file((dir / L"sample.bmp").wstring()));
        pool.put_cached(L"k" + std::to_wstring(i), im, false);
    }
    check(pool.image_cache_count() <= kMaxDecodeCacheEntries && pool.get_cached(L"k0") == nullptr, "LRU cache evicts oldest beyond cap");
}

static void test_algorithms_and_ui_contracts(const fs::path& dir) {
    // dt-independent damping matches across 60Hz and 120Hz
    float v60 = 0.0f, v120 = 0.0f;
    for (int i = 0; i < 30; ++i) v60 = exp_smooth(v60, 100.0f, 16.0f, 1.0f / 60.0f);
    for (int i = 0; i < 60; ++i) v120 = exp_smooth(v120, 100.0f, 16.0f, 1.0f / 120.0f);
    check(std::fabs(v60 - v120) < 0.05f, "60Hz/120Hz damping equivalence");

    // Natural sort order
    check(compare_natural_names(L"img2.png", L"img10.png") < 0, "Natural sort img2 < img10");
    check(is_supported_image_path(L"test.psd") && is_supported_image_path(L"raw.CR2") && is_supported_image_path(L"pic.avif"),
          "Extensions include PSD/CR2/AVIF");

    const auto filter = open_image_filter();
    std::vector<std::wstring_view> fields;
    for (size_t start = 0; start < filter.size();) {
        const auto end = filter.find(L'\0', start);
        if (end == std::wstring::npos || end == start) break;
        fields.emplace_back(filter.data() + start, end - start);
        start = end + 1;
    }
    check(fields.size() == 30 && fields.back() == L"*.*" && filter.back() == L'\0',
          "Open dialog has aggregate, 13 format groups and all files with double NUL");
    if (fields.size() >= 2) {
        const std::wstring masks = L";" + std::wstring(fields[1]) + L";";
        bool complete = std::count(masks.begin(), masks.end(), L';') == 44;
        for (auto ext : kSupportedExtensions) {
            const auto token = L";*." + std::wstring(ext.begin(), ext.end()) + L";";
            complete = complete && masks.find(token) != std::wstring::npos;
        }
        check(complete, "Default open filter covers all 43 image extensions");
    }

    // Real catalogs must affect filter labels on each language change, without
    // changing any wildcard pair or leaving the dialog with a single NUL.
    {
        using namespace coop::ui_d2d;
        const auto previousAppearance = CurrentAppearance();
        const auto previousDirectory = GetHudI18nDirectory();
        const auto hudDir = fs::path(__FILE__).parent_path().parent_path().parent_path().parent_path()
            / L"resources" / L"i18n" / L"hud";
        check(fs::exists(hudDir / L"ja.json"), "PhotoViewer test uses shipped HUD catalogs");
        SetHudI18nDirectory(hudDir.wstring());
        struct FilterLabels {
            const char* language;
            const wchar_t* aggregate;
            const wchar_t* allFiles;
        };
        for (const auto& expected : {
                 FilterLabels{"en", L"All supported images", L"All files (*.*)"},
                 FilterLabels{"zh", L"所有支持的图像", L"所有文件 (*.*)"},
                 FilterLabels{"ja", L"対応するすべての画像", L"すべてのファイル (*.*)"},
                 FilterLabels{"ar", L"كل الصور المدعومة", L"كل الملفات \u2066(*.*)\u2069"},
                 FilterLabels{"en", L"All supported images", L"All files (*.*)"}}) {
            auto appearance = previousAppearance;
            appearance.language = expected.language;
            (void)PublishAppearance(appearance);
            const auto localized = open_image_filter();
            std::vector<std::wstring_view> localizedFields;
            for (size_t start = 0; start < localized.size();) {
                const auto end = localized.find(L'\0', start);
                if (end == std::wstring::npos || end == start) break;
                localizedFields.emplace_back(localized.data() + start, end - start);
                start = end + 1;
            }
            const auto labelMatch = localizedFields.size() == 30 &&
                localizedFields.front() == expected.aggregate && localizedFields[28] == expected.allFiles;
            check(labelMatch, "Open dialog filter labels follow the active HUD language");
            // One final NUL in the std::wstring and another provided by c_str().
            check(std::count(localized.begin(), localized.end(), L'\0') == 30 &&
                !localized.empty() && localized.back() == L'\0' &&
                localized.c_str()[localized.size()] == L'\0',
                "Localized Win32 filter is terminated by two NULs");
            bool samePatterns = localizedFields.size() == 30 && fields.size() == 30;
            if (samePatterns) {
                for (size_t i = 1; i < fields.size(); i += 2) {
                    samePatterns = samePatterns && localizedFields[i] == fields[i];
                }
            }
            check(samePatterns, "Localization preserves all wildcard patterns and format groups");
        }
        SetHudI18nDirectory(previousDirectory);
        (void)PublishAppearance(previousAppearance);
    }

    // XMP GPano marker detection
    const std::string xmp = "<x:xmpmeta GPano:ProjectionType=\"equirectangular\"></x:xmpmeta>";
    check(has_xmp_gpano_marker({reinterpret_cast<const uint8_t*>(xmp.data()), xmp.size()}), "XMP GPano marker");

    // CommandBus OCR JSON format
    const std::string j = build_ocr_payload_json(L"F:\\pic\\a.png", "job_1");
    check(j.find("\"id\":\"job_1\"") != std::string::npos && j.find("F:\\\\pic\\\\a.png") != std::string::npos, "OCR JSON escaping");

    // Four orthogonal theme combos & 400 weight
    for (auto acc : {coop::ui_d2d::ThemeAccent::Clay, coop::ui_d2d::ThemeAccent::Blue}) {
        for (auto md : {coop::ui_d2d::ResolvedThemeMode::Light, coop::ui_d2d::ResolvedThemeMode::Dark}) {
            const auto& th = coop::ui_d2d::GetThemeTokens(acc, md);
            check(th.typography.controlWeight == 400 && th.typography.bodyWeight == 400, "Theme font weight 400");
        }
    }

    // Dynamic nowrap pill measurement for long shortcuts
    Microsoft::WRL::ComPtr<IDWriteFactory> dw;
    if (SUCCEEDED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), reinterpret_cast<IUnknown**>(dw.GetAddressOf())))) {
        coop::viewer::tests::test_viewer_hud_l10n(dw.Get(), fs::path(__FILE__).parent_path().parent_path().parent_path().parent_path() /
                                               L"resources" / L"i18n" / L"hud", check);
        const auto& th = coop::ui_d2d::GetThemeTokens(coop::ui_d2d::ThemeAccent::Clay, coop::ui_d2d::ResolvedThemeMode::Light);
        coop::ui_d2d::PillStyle ps;
        coop::ui_d2d::PillMetrics pm{};
        coop::ui_d2d::PillContent pc{coop::ui_d2d::IconId::ToolOcr, L"识字", L"Ctrl+Alt+Shift+C"};
        check(SUCCEEDED(coop::ui_d2d::MeasureDynamicPill(dw.Get(), pc, ps, th, &pm)) && !pm.didWrap && pm.labelLineCount <= 1,
              "No-wrap pill for Ctrl+Alt+Shift+C");
        LayoutState ls{};
        ls.viewW = 1280.0f; ls.viewH = 720.0f; ls.siblingCount = 3;
        const auto layout = compute_viewer_layout(ls, dw.Get(), th);
        check(!layout.separators.empty(), "Floating HUD emits 1px group separators");

        // Windowed mode OpenImageFile button must not be shadowed by fullscreen closeCorner.
        bool foundOpen = false;
        for (const auto& b : layout.buttons) {
            if (b.action == ToolbarAction::OpenImageFile) {
                foundOpen = true;
                const auto hit = hit_test_viewer_ui(layout, b.rect.cx(), b.rect.cy(), true);
                check(hit.kind == HitKind::Button && hit.action == ToolbarAction::OpenImageFile,
                      "Windowed OpenImageFile center hits button, not closeCorner");
            }
        }
        check(foundOpen, "OpenImageFile button present in topBar");

        // Narrow/high-DPI viewports (100%/150%/200%) must keep all toolbar buttons inside bars with zero overlap.
        for (float dpiScale : {1.0f, 1.5f, 2.0f}) {
            for (float vw : {360.0f, 440.0f, 520.0f, 960.0f}) {
                LayoutState narrow{};
                narrow.viewW = vw; narrow.viewH = 420.0f; narrow.dpiScale = dpiScale;
                narrow.siblingCount = 5; narrow.panoramaDetected = true; narrow.isAnimated = true;
                const auto nl = compute_viewer_layout(narrow, dw.Get(), th);
                bool inside = true;
                bool nonOverlap = true;
                for (size_t i = 0; i < nl.buttons.size(); ++i) {
                    const auto& br = nl.buttons[i].rect;
                    const bool inTop = br.top >= nl.topBar.top && br.bottom <= nl.topBar.bottom &&
                                       br.left >= nl.topBar.left && br.right <= nl.topBar.right;
                    const bool inBot = br.top >= nl.bottomBar.top && br.bottom <= nl.bottomBar.bottom &&
                                       br.left >= nl.bottomBar.left && br.right <= nl.bottomBar.right;
                    const bool inAnim = br.top >= nl.animBar.top && br.bottom <= nl.animBar.bottom &&
                                        br.left >= nl.animBar.left && br.right <= nl.animBar.right;
                    if (!inTop && !inBot && !inAnim) inside = false;
                    for (size_t k = i + 1; k < nl.buttons.size(); ++k) {
                        const auto& o = nl.buttons[k].rect;
                        if (br.left < o.right && br.right > o.left && br.top < o.bottom && br.bottom > o.top)
                            nonOverlap = false;
                    }
                }
                check(inside && nonOverlap, "DPI/narrow toolbar buttons stay within bars without overlap");
            }
        }
        const auto& darkMat = coop::ui_d2d::GetAcrylicMaterial(coop::ui_d2d::ThemeAccent::Blue, coop::ui_d2d::ResolvedThemeMode::Dark);
        const auto& lightMat = coop::ui_d2d::GetAcrylicMaterial(coop::ui_d2d::ThemeAccent::Clay, coop::ui_d2d::ResolvedThemeMode::Light);
        check(darkMat.tint.a == 0.82f && lightMat.tint.a == 0.84f && darkMat.selectedBarWidthDip == 12.0f && darkMat.selectedBarHeightDip == 2.5f,
              "Acrylic material matches ux-glass contract");
    }

    // Subprocess real exe tests
#if defined(COOP_PV_EXE_PATH)
    const std::wstring exe = utf8_to_wide(COOP_PV_EXE_PATH);
    check(fs::exists(exe), "CoopTools_PhotoViewer.exe exists");
    check(fs::file_size(exe) < 2u * 1024u * 1024u, "Executable size < 2 MB");
    check(run_subprocess(exe, L"--help") == 0, "Subprocess --help exits 0");
    const auto gif = dir / L"first.gif";
    write_bytes(gif, {'G','I','F','8','9','a',1,0,1,0,128,0,0,0,0,0,255,255,255,
                      44,0,0,0,0,1,0,1,0,0,2,2,68,1,0,59});
    check(run_subprocess(exe, L"--probe-decode \"" + gif.wstring() + L"\"") == 0,
          "GIF as first decode in fresh process releases WIC before COM teardown");
    check(run_subprocess(exe, L"--probe-decode \"" + (dir / L"poster.psd").wstring() + L"\" --report \"" + (dir / L"r_psd.json").wstring() + L"\"") == 0,
          "Subprocess --probe-decode PSD exits 0");
    check(run_subprocess(exe, L"--probe-decode \"" + (dir / L"bad.tga").wstring() + L"\"") == 2,
          "Subprocess --probe-decode corrupt TGA exits 2");
    check(run_subprocess(exe, L"--probe-decode \"" + (dir / L"no_such.png").wstring() + L"\"") == 1,
          "Subprocess --probe-decode missing file exits 1");
    check(run_subprocess(exe, L"\"" + (dir / L"poster.psd").wstring() + L"\" --smoke-test --dark --blue --report \"" + (dir / L"r_smoke.json").wstring() + L"\"") == 0,
          "Subprocess --smoke-test window render + exit 0");
    check(run_subprocess(exe, L"\"" + (dir / L"bad.tga").wstring() + L"\" --smoke-test --light --clay --report \"" + (dir / L"r_smoke_bad.json").wstring() + L"\"") == 2,
          "Subprocess --smoke-test corrupt TGA exits 2");
#endif
}

static void test_dpi_ipc_and_com_safety(const fs::path& dir) {
    // 1. Multi-monitor Per-Monitor DPI v2 initial rect (incl. negative secondary coords & clamping).
    const auto r100 = compute_initial_window_rect(RECT{0, 0, 1920, 1032}, 96);
    check(r100.width == 1040 && r100.height == 680 && r100.x == 440 && r100.y == 176,
          "100% DPI 1080p keeps 1040x680 centered rect");
    const auto r200 = compute_initial_window_rect(RECT{0, 0, 3840, 2064}, 192);
    check(r200.width == 2080 && r200.height == 1360, "200% DPI 4K scales 1040x680 DIP cleanly");
    const auto r150 = compute_initial_window_rect(RECT{0, 0, 1920, 1008}, 144);
    check(r150.width == 1560 && r150.height <= 866 && r150.height >= 630,
          "150% DPI 1080p clamps height to work area ratio");
    const auto rNeg = compute_initial_window_rect(RECT{-2560, 0, 0, 1440}, 144);
    check(rNeg.x < 0 && rNeg.x >= -2560 && rNeg.x + rNeg.width <= 0,
          "Left secondary monitor preserves negative virtual coordinates");
    const auto rZero = compute_initial_window_rect(RECT{0, 0, 640, 440}, 0);
    check(rZero.width <= 640 && rZero.height <= 440 && rZero.width > 0 && rZero.height > 0,
          "Zero DPI falls back safely within small work area");

    // 2. Single-prefix bounded overlapped IPC (ACK, stalled timeout, immediate cancel).
    const std::wstring pidStr = std::to_wstring(GetCurrentProcessId());
    const auto run_pipe_case = [&](const std::wstring& ep, bool sendAck) {
        auto srv = coop::platform_win::create_user_pipe(ep, true);
        check(static_cast<bool>(srv), "Create isolated IPC test pipe");
        if (!srv) return IpcDispatchResult{};
        coop::foundation::UniqueHandle stopEv(CreateEventW(nullptr, TRUE, FALSE, nullptr));
        std::thread srvThr([hPipe = srv.value().get(), stop = stopEv.get(), sendAck]() {
            coop::foundation::UniqueHandle ioEv(CreateEventW(nullptr, TRUE, FALSE, nullptr));
            OVERLAPPED ov{}; ov.hEvent = ioEv.get();
            if (!ConnectNamedPipe(hPipe, &ov) && GetLastError() == ERROR_IO_PENDING) {
                HANDLE hs[2]{ioEv.get(), stop};
                if (WaitForMultipleObjects(2, hs, FALSE, 2000) != WAIT_OBJECT_0) {
                    CancelIoEx(hPipe, &ov); DWORD ign = 0; (void)GetOverlappedResult(hPipe, &ov, &ign, TRUE);
                    return;
                }
            }
            if (!sendAck) { WaitForSingleObject(stop, 2000); DisconnectNamedPipe(hPipe); return; }
            std::vector<uint8_t> req(256);
            ResetEvent(ioEv.get()); ov = {}; ov.hEvent = ioEv.get();
            DWORD got = 0;
            if (!ReadFile(hPipe, req.data(), static_cast<DWORD>(req.size()), &got, &ov) &&
                GetLastError() == ERROR_IO_PENDING) {
                HANDLE hs[2]{ioEv.get(), stop};
                if (WaitForMultipleObjects(2, hs, FALSE, 1500) == WAIT_OBJECT_0) (void)GetOverlappedResult(hPipe, &ov, &got, FALSE);
                else { CancelIoEx(hPipe, &ov); (void)GetOverlappedResult(hPipe, &ov, &got, TRUE); }
            }
            uint8_t ack[20]{'C', 'O', 'O', 'P', 1, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0};
            ResetEvent(ioEv.get()); ov = {}; ov.hEvent = ioEv.get();
            DWORD sent = 0;
            if (!WriteFile(hPipe, ack, sizeof(ack), &sent, &ov) && GetLastError() == ERROR_IO_PENDING) {
                WaitForSingleObject(ioEv.get(), 1000);
                (void)GetOverlappedResult(hPipe, &ov, &sent, FALSE);
            }
            DisconnectNamedPipe(hPipe);
        });
        auto res = send_command_bus_pin(L"test.png", nullptr, sendAck ? 1500u : 150u, ep);
        SetEvent(stopEv.get());
        if (srvThr.joinable()) srvThr.join();
        return res;
    };
    check(run_pipe_case(L"PvIpcOk." + pidStr, true).ok, "Single-prefix overlapped IPC receives ACK");
    const ULONGLONG t0 = GetTickCount64();
    const auto timed = run_pipe_case(L"PvIpcTo." + pidStr, false);
    const ULONGLONG elapsed = GetTickCount64() - t0;
    check(!timed.ok && elapsed < 1200ull, "Stalled IPC pipe times out within bounded deadline");
    coop::foundation::UniqueHandle preCanceled(CreateEventW(nullptr, TRUE, TRUE, nullptr));
    check(!send_command_bus_ocr(L"test.png", preCanceled.get(), 2500u, L"PvIpcNoSuch." + pidStr).ok,
          "Pre-signaled cancelEvent aborts IPC immediately");

    // 3. Fresh decode pool worker: PSD shell fallback -> GIF -> SVG -> clean STA/TLS teardown.
    const auto gifP = dir / L"pool_com.gif";
    write_bytes(gifP, {'G','I','F','8','9','a',1,0,1,0,128,0,0,0,0,0,255,255,255,
                       44,0,0,0,0,1,0,1,0,0,2,2,68,1,0,59});
    ViewerDecodePool comPool;
    auto wait_res = [&](const std::wstring& p, bool allowShell) {
        const auto g = comPool.begin_navigation();
        comPool.request_image(0, p, true, allowShell);
        DecodeResultMsg got{};
        const auto dl = GetTickCount64() + 5000;
        while (GetTickCount64() < dl) {
            if (comPool.pop_image_result(got) && got.generation == g) return got;
            Sleep(1);
        }
        return got;
    };
    const auto rPsd = wait_res((dir / L"bad.psd").wstring(), true);
    check(rPsd.image != nullptr, "Fresh worker executes PSD fallback under initialized STA COM");
    const auto rGif = wait_res(gifP.wstring(), false);
    check(rGif.image && rGif.image->ok(), "Worker decodes GIF via shared thread_wic_factory");
    const auto rSvg = wait_res((dir / L"circle.svg").wstring(), false);
    check(rSvg.image && rSvg.image->ok(), "Worker decodes SVG via thread-local WARP D2D context");
    comPool.stop();

    // 4. Malformed APNG with fcTL sub-rect exceeding IHDR canvas is safely rejected.
    std::vector<uint8_t> badApng = {137, 80, 78, 71, 13, 10, 26, 10};
    auto add_chunk = [&](const char tag[4], const std::vector<uint8_t>& pl) {
        append_be32(badApng, static_cast<uint32_t>(pl.size()));
        badApng.insert(badApng.end(), tag, tag + 4);
        badApng.insert(badApng.end(), pl.begin(), pl.end());
        append_be32(badApng, 0u);
    };
    std::vector<uint8_t> ihdr;
    append_be32(ihdr, 4); append_be32(ihdr, 4); ihdr.insert(ihdr.end(), {8, 6, 0, 0, 0});
    add_chunk("IHDR", ihdr);
    std::vector<uint8_t> actl; append_be32(actl, 1); append_be32(actl, 0); add_chunk("acTL", actl);
    std::vector<uint8_t> fctl;
    append_be32(fctl, 0); append_be32(fctl, 8); append_be32(fctl, 8); // 8x8 > 4x4 canvas!
    append_be32(fctl, 0); append_be32(fctl, 0); append_be16(fctl, 1); append_be16(fctl, 10);
    fctl.insert(fctl.end(), {0, 0});
    add_chunk("fcTL", fctl);
    add_chunk("IDAT", {0x78, 0x9C, 0x03, 0x00, 0x00, 0x00, 0x00, 0x01});
    add_chunk("IEND", {});
    const auto badApngP = dir / L"bad_fctl.apng";
    write_bytes(badApngP, badApng);
    const auto apngRes = decode_image_file(badApngP.wstring(), false);
    check(apngRes.decoderUsed != "native-apng", "Malformed APNG fcTL sub-rect is rejected by native-apng");
}

static void test_atomic_png_publication(const fs::path& sandbox) {
    const auto dir = sandbox / L"png_publication";
    std::error_code ec;
    check(fs::create_directory(dir, ec), "PNG publication fixture directory");
    if (ec || !fs::is_directory(dir)) return;
    const auto target = dir / L"existing.png";
    const auto absent = dir / L"new.png";
    const std::vector<uint8_t> old{1, 2, 3, 4, 5, 6, 7};
    const auto read = [](const fs::path& p) {
        std::ifstream in(p, std::ios::binary);
        return std::vector<uint8_t>(std::istreambuf_iterator<char>(in), {});
    };
    const auto entries = [&] {
        return std::distance(fs::directory_iterator(dir), fs::directory_iterator());
    };
    const ImageFrame frame{1, 1, 0, {0, 0, 0, 255}};
    int writes = 0;
    const auto partialFailure = [&](IStream* stream, const ImageFrame&, std::span<uint8_t>) {
        const uint8_t partial[]{91, 92, 93};
        ULONG n{};
        if (SUCCEEDED(stream->Write(partial, static_cast<ULONG>(sizeof(partial)), &n)) &&
            n == sizeof(partial)) ++writes;
        return false; // Encoder/commit reports failure after writing bytes.
    };
    write_bytes(target, old);
    const auto countBefore = entries();
    check(!save_png_with_writer(target.wstring(), frame, partialFailure) && writes == 1,
          "PNG partial writer failure is propagated");
    check(read(target) == old, "PNG partial writer failure preserves existing target bytes");
    check(entries() == countBefore, "PNG failed overwrite leaves no temporary file");

    const auto countBeforeNew = entries();
    check(!save_png_with_writer(absent.wstring(), frame, partialFailure) && writes == 2,
          "PNG new-file partial writer failure is propagated");
    check(!fs::exists(absent) && entries() == countBeforeNew,
          "PNG failed new export leaves no target or temporary file");

    write_bytes(target, old);
    {
        const coop::foundation::UniqueHandle locked(CreateFileW(target.c_str(), GENERIC_READ, FILE_SHARE_READ,
            nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
        check(static_cast<bool>(locked), "PNG locked overwrite fixture");
        if (locked) {
            const auto beforeLock = entries();
            check(!save_frame_as_png(target.wstring(), frame), "PNG export refuses replacement of locked target");
            check(read(target) == old && entries() == beforeLock,
                  "PNG locked replacement preserves target and removes temporary file");
        }
    }

    const auto beforeSuccess = entries();
    check(save_frame_as_png(target.wstring(), frame), "PNG successful WIC overwrite publishes");
    const auto roundTrip = decode_image_file(target.wstring());
    check(roundTrip.ok() && roundTrip.frames[0].bgraPremul == frame.bgraPremul,
          "PNG successful replacement decodes to the original pixels");
    check(entries() == beforeSuccess, "PNG successful overwrite leaves no temporary file");
}

int main() {
    const fs::path sandbox = fs::current_path() / (L"coop_pv_test_" + std::to_wstring(GetCurrentProcessId()));
    std::error_code ec;
    if (!fs::create_directory(sandbox, ec) || !std::ofstream(sandbox / "portable.flag")) return 1;

    test_extra_and_psd(sandbox);
    test_atomic_png_publication(sandbox);
    coop::viewer::tests::test_png_security(sandbox, check);
    test_rgb_dds_and_psd_samples(sandbox);
    ViewerAppTests::navigation(sandbox);
    ViewerAppTests::modal_actions();
    test_corrupt_and_fallbacks(sandbox);
    test_algorithms_and_ui_contracts(sandbox);
    test_dpi_ipc_and_com_safety(sandbox);

    fs::remove_all(sandbox, ec);
    std::cout << "CoopPhotoViewer tests: " << gPass << " passed, " << gFail << " failed.\n";
    return gFail == 0 ? 0 : 1;
}
