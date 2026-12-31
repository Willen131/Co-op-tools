// Purpose: Entry point for CoopTools_PhotoViewer.exe and CLI probe mode.
// Entry: wWinMain.
// Layer: L5 ui_host
// Thread: UI-Thread.
// Ownership: RAII ViewerApp; zero leaked handles or registry writes.
// License: GPL-3.0

#include <windows.h>
#include <coop/foundation.h>
#include <shellapi.h>

#include <cwctype>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

#include "decoder_dispatch.h"
#include "viewer_app.h"
#include "viewer_folder.h"
#include "viewer_ipc.h"
#include "viewer_types.h"

namespace {

bool eq_ci(std::wstring_view a, std::wstring_view b) noexcept {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        if (std::towlower(a[i]) != std::towlower(b[i])) return false;
    }
    return true;
}

std::string json_escape(std::string_view s) {
    std::string out;
    out.reserve(s.size() + 8u);
    for (char c : s) {
        if (c == '\\') out += "\\\\";
        else if (c == '"') out += "\\\"";
        else if (c == '\n') out += "\\n";
        else if (c == '\r') out += "\\r";
        else out += c;
    }
    return out;
}

int write_probe_report(const coop::viewer::ViewerOptions& opts) noexcept {
    auto img = coop::viewer::decode_image_file(opts.probeDecodePath, false);
    int code = 0;
    if (!img.ok()) {
        if (img.error == coop::viewer::DecodeErrorCode::FileNotFound) code = 1;
        else if (img.error == coop::viewer::DecodeErrorCode::MissingCodec) code = 3;
        else code = 2;
    }
    std::string json = "{\"ok\":" + std::string(img.ok() ? "true" : "false") +
                       ",\"width\":" + std::to_string(img.width) +
                       ",\"height\":" + std::to_string(img.height) +
                       ",\"frames\":" + std::to_string(img.frames.size()) +
                       ",\"layers\":" + std::to_string(img.layerCount) +
                       ",\"alpha\":" + (img.hasAlpha ? "true" : "false") +
                       ",\"animated\":" + (img.isAnimated ? "true" : "false") +
                       ",\"vector\":" + (img.isVector ? "true" : "false") +
                       ",\"fallback\":" + (img.isSnapshotFallback ? "true" : "false") +
                       ",\"panorama\":" + (coop::viewer::is_panorama(img.panoramaKind) ? "true" : "false") +
                       ",\"format\":\"" + json_escape(img.formatLabel) + "\"" +
                       ",\"decoder\":\"" + json_escape(img.decoderUsed) + "\"" +
                       ",\"errorCode\":" + std::to_string(static_cast<int>(img.error)) +
                       ",\"errorDetail\":\"" + json_escape(coop::viewer::wide_to_utf8(img.errorDetail)) + "\"}\n";
    if (!opts.reportPath.empty()) {
        std::ofstream ofs(opts.reportPath, std::ios::binary | std::ios::trunc);
        if (ofs) ofs << json;
    } else if (HANDLE hOut = GetStdHandle(STD_OUTPUT_HANDLE); hOut && hOut != INVALID_HANDLE_VALUE) {
        DWORD written = 0;
        WriteFile(hOut, json.data(), static_cast<DWORD>(json.size()), &written, nullptr);
    }
    return code;
}

coop::viewer::ViewerOptions parse_args(int argc, wchar_t** argv) {
    coop::viewer::ViewerOptions o;
    for (int i = 1; i < argc; ++i) {
        const std::wstring_view a = argv[i];
        if (eq_ci(a, L"--help") || eq_ci(a, L"-h")) o.showHelp = true;
        else if (eq_ci(a, L"--slideshow")) o.slideshow = true;
        else if (eq_ci(a, L"--windowed")) o.windowed = true;
        else if (eq_ci(a, L"--fullscreen")) o.windowed = false;
        else if (eq_ci(a, L"--show-info")) o.showInfo = true;
        else if (eq_ci(a, L"--dark")) { o.darkMode = true; o.explicitMode = true; }
        else if (eq_ci(a, L"--light")) { o.darkMode = false; o.explicitMode = true; }
        else if (eq_ci(a, L"--blue")) o.accent = coop::ui_d2d::ThemeAccent::Blue;
        else if (eq_ci(a, L"--clay")) o.accent = coop::ui_d2d::ThemeAccent::Clay;
        else if (eq_ci(a, L"--no-single-instance")) o.noSingleInstance = true;
        else if (eq_ci(a, L"--smoke-test")) { o.smokeTest = true; o.noSingleInstance = true; }
        else if (eq_ci(a, L"--probe-decode") && i + 1 < argc) o.probeDecodePath = argv[++i];
        else if (eq_ci(a, L"--report") && i + 1 < argc) o.reportPath = argv[++i];
        else if (eq_ci(a, L"--appearance-file") && i + 1 < argc) o.appearanceFile = argv[++i];
        else if (!a.empty() && a[0] != L'-' && o.imagePath.empty()) o.imagePath = std::wstring(a);
    }
    return o;
}

} // namespace

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, PWSTR, int showCmd) {
    (void)SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32);
    int argc = 0;
    wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    coop::viewer::ViewerOptions opts;
    if (argv) {
        opts = parse_args(argc, argv);
        LocalFree(argv);
    }
    if (opts.showHelp) {
        const char help[] =
            "CoopTools_PhotoViewer.exe [image_path] [--slideshow] [--windowed|--fullscreen] "
            "[--clay|--blue] [--light|--dark] [--show-info] [--no-single-instance] "
            "[--smoke-test] [--probe-decode <path>] [--report <json>]\n";
        if (HANDLE hOut = GetStdHandle(STD_OUTPUT_HANDLE); hOut && hOut != INVALID_HANDLE_VALUE) {
            DWORD w = 0; WriteFile(hOut, help, sizeof(help) - 1, &w, nullptr);
        }
        return 0;
    }
    if (!opts.probeDecodePath.empty()) return write_probe_report(opts);
    if (!opts.noSingleInstance && !opts.imagePath.empty() &&
        coop::viewer::try_forward_to_existing_viewer(opts.imagePath)) {
        return 0;
    }
    coop::viewer::ViewerApp app(opts);
    return app.run(hInst, showCmd);
}
