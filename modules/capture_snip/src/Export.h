// Purpose: PNG encoding and user-directed output
// Entry: encodePng
// Layer: L4 capture_snip
// Thread: UI thread, event-driven OCR waiter
// Ownership: creator retains a file handle through decode or workbench release
// License: GPL-3.0
#pragma once
#include "Image.h"
#include <filesystem>
#include <thread>
#include <atomic>
namespace coop::capture_snip {
std::vector<BYTE> encodePng(const Image &);
std::vector<BYTE> encodeFile(const Image &, const std::filesystem::path &);
void saveImageFile(const Image &image, const std::filesystem::path &path);
// A receiver may consume the PNG asynchronously after CommandBus::Dispatch.
class TransferPng {
    std::filesystem::path file;
    HANDLE owner = INVALID_HANDLE_VALUE;
    HANDLE stop{}, superseded{}, ready{};
    std::thread waiter;
    std::atomic<bool> finished{};
    void awaitRelease(DWORD grace) noexcept;
public:
    explicit TransferPng(const Image &, bool sandboxed, bool ocr = false, DWORD grace = 30000, bool translate = false);
    ~TransferPng();
    TransferPng(const TransferPng &) = delete;
    TransferPng &operator=(const TransferPng &) = delete;
    std::string payload() const;
    bool released() const noexcept { return finished.load(); }
    void supersede() const noexcept { SetEvent(superseded); }
};
enum class ExportResult { Cancelled, Complete, DibOnly, PngOnly };
struct ClipboardApi {
    decltype(&RegisterClipboardFormatW) registerFormat;
    decltype(&OpenClipboard) open;
    decltype(&EmptyClipboard) empty;
    decltype(&SetClipboardData) set;
    decltype(&CloseClipboard) close;
};
ExportResult exportImage(HWND, const Image &, bool save, const ClipboardApi &clipboard);
inline ExportResult exportImage(HWND wnd, const Image &image, bool save) {
    return exportImage(wnd, image, save,
                       {RegisterClipboardFormatW, OpenClipboard, EmptyClipboard, SetClipboardData, CloseClipboard});
}
} // namespace coop::capture_snip
