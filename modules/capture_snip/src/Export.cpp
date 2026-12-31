// Purpose: WIC file formats and clipboard images from one immutable preview
// Entry: exportImage
// Layer: L4 capture_snip
// Thread: UI thread, bounded event waits for OCR transfers
// Ownership: only the CREATE_NEW producer controls transfer lifetime
// License: GPL-3.0
#include "Export.h"
#include <coop/foundation.h>
#include <wincodec.h>
#include <wrl/client.h>
#include <shobjidl.h>
#include <memory>
#include <utility>
namespace coop::capture_snip {
using Microsoft::WRL::ComPtr;
namespace {
void check(HRESULT hr) {
    if (FAILED(hr))
        throw std::runtime_error("Image export failed");
}
struct Block {
    HGLOBAL h{};
    explicit Block(size_t n) : h(GlobalAlloc(GMEM_MOVEABLE, n)) {
        if (!h)
            throw std::bad_alloc();
    }
    ~Block() {
        if (h)
            GlobalFree(h);
    }
    void *lock() {
        auto p = GlobalLock(h);
        if (!p)
            throw std::bad_alloc();
        return p;
    }
    bool publish(const ClipboardApi &clipboard, UINT format) {
        if (!format || !clipboard.set(format, h))
            return false;
        h = nullptr;
        return true;
    }
};
// Composite straight alpha over white for destinations without transparency.
Pixel opaque(Pixel p) {
    const auto a = p >> 24;
    if (a == 255) return p;
    auto component = [&](int shift) {
        return ((((p >> shift) & 255u) * a + 127) / 255 + 255 - a) << shift;
    };
    return 0xff000000u | component(16) | component(8) | component(0);
}
std::vector<BYTE> encode(const Image &image, REFGUID container) {
    if (!image.hasPixels())
        throw std::invalid_argument("Empty image");
    ComPtr<IStream> stream;
    check(CreateStreamOnHGlobal(nullptr, TRUE, &stream));
    ComPtr<IWICImagingFactory> factory;
    check(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory)));
    ComPtr<IWICBitmapEncoder> enc;
    check(factory->CreateEncoder(container, nullptr, &enc));
    check(enc->Initialize(stream.Get(), WICBitmapEncoderNoCache));
    ComPtr<IWICBitmapFrameEncode> frame;
    check(enc->CreateNewFrame(&frame, nullptr));
    check(frame->Initialize(nullptr));
    check(frame->SetSize(image.w, image.h));
    const bool alpha = container == GUID_ContainerFormatPng;
    const auto requested = alpha ? GUID_WICPixelFormat32bppBGRA : GUID_WICPixelFormat24bppBGR;
    auto format = requested;
    check(frame->SetPixelFormat(&format));
    if (format != requested) throw std::runtime_error("Unsupported pixel format");
    if (alpha) {
        check(frame->WritePixels(image.h, 4 * image.w, UINT(image.data.size() * 4),
                                 reinterpret_cast<BYTE *>(const_cast<Pixel *>(image.data.data()))));
    } else {
        std::vector<BYTE> bgr(3 * image.w);
        for (int y = 0; y < image.h; ++y) {
            for (int x = 0; x < image.w; ++x) {
                const auto p = opaque(image.row(y)[x]);
                memcpy(bgr.data() + 3 * x, &p, 3);
            }
            check(frame->WritePixels(1, UINT(bgr.size()), UINT(bgr.size()), bgr.data()));
        }
    }
    check(frame->Commit());
    check(enc->Commit());
    STATSTG stats{};
    check(stream->Stat(&stats, STATFLAG_NONAME));
    check(stream->Seek({}, STREAM_SEEK_SET, nullptr));
    std::vector<BYTE> bytes(size_t(stats.cbSize.QuadPart));
    ULONG n{};
    check(stream->Read(bytes.data(), ULONG(bytes.size()), &n));
    if (n != bytes.size())
        throw std::runtime_error("Short stream");
    return bytes;
}
} // namespace
std::vector<BYTE> encodePng(const Image &image) {
    return encode(image, GUID_ContainerFormatPng);
}
std::vector<BYTE> encodeFile(const Image &image, const std::filesystem::path &path) {
    const auto ext = path.extension().wstring();
    if (!_wcsicmp(ext.c_str(), L".jpg") || !_wcsicmp(ext.c_str(), L".jpeg"))
        return encode(image, GUID_ContainerFormatJpeg);
    if (!_wcsicmp(ext.c_str(), L".bmp")) return encode(image, GUID_ContainerFormatBmp);
    if (!_wcsicmp(ext.c_str(), L".png")) return encodePng(image);
    throw std::invalid_argument("Unsupported file extension");
}
void saveImageFile(const Image &image, const std::filesystem::path &path) {
    if (path.empty())
        throw std::invalid_argument("Empty export path");
    const auto bytes = encodeFile(image, path);
    GUID id{};
    check(CoCreateGuid(&id));
    wchar_t name[40]{};
    if (!StringFromGUID2(id, name, int(std::size(name))))
        throw std::runtime_error("Invalid file ID");
    auto dir = path.parent_path();
    if (dir.empty())
        dir = L".";
    const auto tempPath = dir / (path.filename().wstring() + L"." + name + L".tmp");
    HANDLE raw = CreateFileW(tempPath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                             FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (raw == INVALID_HANDLE_VALUE)
        throw std::runtime_error("Cannot save image");
    struct Guard {
        HANDLE handle;
        const std::filesystem::path &tmpPath;
        bool committed = false;
        Guard(HANDLE h, const std::filesystem::path &p) noexcept : handle(h), tmpPath(p) {}
        Guard(const Guard &) = delete;
        Guard &operator=(const Guard &) = delete;
        ~Guard() {
            if (handle != INVALID_HANDLE_VALUE)
                CloseHandle(handle);
            if (!committed)
                DeleteFileW(tmpPath.c_str());
        }
    } guard(raw, tempPath);
    for (size_t offset = 0; offset < bytes.size();) {
        const size_t remaining = bytes.size() - offset;
        const DWORD chunk = static_cast<DWORD>((std::min)(remaining, size_t{1} << 20));
        DWORD written{};
        if (!WriteFile(guard.handle, bytes.data() + offset, chunk, &written, nullptr) || written == 0)
            throw std::runtime_error("Short write");
        offset += written;
    }
    if (!FlushFileBuffers(guard.handle))
        throw std::runtime_error("Flush failed");
    HANDLE h = std::exchange(guard.handle, INVALID_HANDLE_VALUE);
    if (!CloseHandle(h))
        throw std::runtime_error("Close failed");
    if (!MoveFileExW(tempPath.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
        throw std::runtime_error("Cannot save image");
    guard.committed = true;
}
TransferPng::TransferPng(const Image &image, bool sandboxed, bool ocr, DWORD grace, bool translate) {
    namespace fs = std::filesystem;
    std::wstring executable(32768, L'\0');
    const DWORD n = GetModuleFileNameW(nullptr, executable.data(), DWORD(executable.size()));
    if (!n || n >= executable.size()) throw std::runtime_error("Executable path unavailable");
    executable.resize(n);
    const auto root = sandboxed ? fs::current_path() : fs::path(executable).parent_path();
    const bool portable = fs::is_regular_file(root / L"portable.flag");
    if (sandboxed && !portable) throw std::runtime_error("Missing sandbox");
    auto dir = portable ? root / L"data" : fs::temp_directory_path();
    if (!dir.is_absolute() || dir.native().size() < 2 || dir.native()[1] != L':' ||
        GetDriveTypeW(dir.root_path().c_str()) == DRIVE_REMOTE)
        throw std::runtime_error("Local temporary directory required");
    if (portable) fs::create_directory(dir);
    if (GetFileAttributesW(dir.c_str()) & FILE_ATTRIBUTE_REPARSE_POINT)
        throw std::runtime_error("Redirected temporary directory");
    GUID id{};
    check(CoCreateGuid(&id));
    wchar_t name[40]{};
    if (!StringFromGUID2(id, name, int(std::size(name)))) throw std::runtime_error("Invalid file ID");
    file = dir / (std::wstring(translate ? L"CoopTools-Snip-Translate-" : L"CoopTools-Snip-") + name + L".png");
    auto bytes = encodePng(image);
    // Keep the original file object, denying rename, replacement and writes.
    // Only this CREATE_NEW may request delete-on-close. No path or notification
    // from the receiver ever grants a right to delete.
    const DWORD flags = FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_OPEN_REPARSE_POINT |
                        (ocr ? FILE_FLAG_DELETE_ON_CLOSE | FILE_FLAG_OVERLAPPED : 0);
    HANDLE h = CreateFileW(file.c_str(), GENERIC_WRITE | DELETE, FILE_SHARE_READ,
                           nullptr, CREATE_NEW, flags, nullptr);
    if (h == INVALID_HANDLE_VALUE) throw std::runtime_error("PNG transfer unavailable");
    try {
        DWORD written{};
        OVERLAPPED io{};
        bool ok = WriteFile(h, bytes.data(), DWORD(bytes.size()), &written, ocr ? &io : nullptr) != FALSE;
        if (ocr && (ok || GetLastError() == ERROR_IO_PENDING))
            ok = GetOverlappedResult(h, &io, &written, TRUE) != FALSE;
        if (!ok || written != bytes.size())
            throw std::runtime_error("Incomplete PNG transfer");
        if (!ocr) {
            // Pin's synchronous WIC decoder does not share write/delete.
            // Keep an attributes-only handle to prevent file ID recycling.
            owner = ReOpenFile(h, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, 0);
            if (owner == INVALID_HANDLE_VALUE) throw std::runtime_error("PNG identity unavailable");
            CloseHandle(h);
            return;
        }
        owner = h;
        stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        superseded = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        ready = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!stop || !superseded || !ready) throw std::runtime_error("OCR wait unavailable");
        waiter = std::thread(&TransferPng::awaitRelease, this, grace);
    } catch (...) {
        if (!ocr) {
            FILE_DISPOSITION_INFO remove{TRUE};
            SetFileInformationByHandle(h, FileDispositionInfo, &remove, sizeof(remove));
        }
        CloseHandle(h);
        for (auto event : {stop, superseded, ready}) if (event) CloseHandle(event);
        throw;
    }
}
void TransferPng::awaitRelease(DWORD grace) noexcept {
    // GPUI's shared file lock spans the whole file. Take one exclusive byte
    // beyond every possible PNG, so normal preview/WIC reads never collide.
    // Timeout ends admission only. A live lease can outlast it indefinitely.
    HANDLE admission[]{stop, superseded};
    if (WaitForMultipleObjects(2, admission, FALSE, grace) != WAIT_OBJECT_0) {
        OVERLAPPED lock{};
        lock.Offset = MAXDWORD;
        lock.hEvent = ready;
        if (!LockFileEx(owner, LOCKFILE_EXCLUSIVE_LOCK, 0, 1, 0, &lock) &&
            GetLastError() == ERROR_IO_PENDING) {
            HANDLE events[]{stop, ready};
            if (WaitForMultipleObjects(2, events, FALSE, INFINITE) != WAIT_OBJECT_0 + 1)
                CancelIoEx(owner, &lock);
            DWORD ignored{};
            GetOverlappedResult(owner, &lock, &ignored, TRUE);
        }
    }
    CloseHandle(std::exchange(owner, INVALID_HANDLE_VALUE));
    if (ready) CloseHandle(std::exchange(ready, nullptr));
    finished.store(true);
}
TransferPng::~TransferPng() {
    if (waiter.joinable()) {
        SetEvent(stop);
        waiter.join();
        for (auto event : {stop, superseded, ready}) if (event) CloseHandle(event);
        return;
    }
    HANDLE target = CreateFileW(file.c_str(), DELETE | FILE_READ_ATTRIBUTES, FILE_SHARE_READ,
                                nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (target != INVALID_HANDLE_VALUE) {
        BY_HANDLE_FILE_INFORMATION a{}, b{};
        if (GetFileInformationByHandle(owner, &a) && GetFileInformationByHandle(target, &b) &&
            !(b.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) && b.nNumberOfLinks == 1 &&
            a.dwVolumeSerialNumber == b.dwVolumeSerialNumber &&
            a.nFileIndexHigh == b.nFileIndexHigh && a.nFileIndexLow == b.nFileIndexLow) {
            FILE_DISPOSITION_INFO remove{TRUE};
            SetFileInformationByHandle(target, FileDispositionInfo, &remove, sizeof(remove));
        }
        CloseHandle(target);
    }
    CloseHandle(owner);
}
std::string TransferPng::payload() const {
    auto utf8 = file.u8string();
    return {reinterpret_cast<const char *>(utf8.data()), utf8.size()};
}
ExportResult exportImage(HWND wnd, const Image &image, bool save, const ClipboardApi &clipboard) {
    if (save) {
        ComPtr<IFileSaveDialog> dlg;
        check(CoCreateInstance(CLSID_FileSaveDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg)));
        const COMDLG_FILTERSPEC spec[]{{L"PNG", L"*.png"}, {L"JPEG", L"*.jpg;*.jpeg"}, {L"BMP", L"*.bmp"}};
        check(dlg->SetFileTypes(UINT(std::size(spec)), spec));
        check(dlg->SetDefaultExtension(L"png"));
        check(dlg->SetFileName(L"CoopTools"));
        check(dlg->SetOptions(FOS_DONTADDTORECENT | FOS_FORCEFILESYSTEM | FOS_NOCHANGEDIR |
                              FOS_OVERWRITEPROMPT | FOS_PATHMUSTEXIST));
        HRESULT hr = dlg->Show(wnd);
        if (hr == HRESULT_FROM_WIN32(ERROR_CANCELLED))
            return ExportResult::Cancelled;
        check(hr);
        ComPtr<IShellItem> file;
        check(dlg->GetResult(&file));
        PWSTR path{};
        check(file->GetDisplayName(SIGDN_FILESYSPATH, &path));
        std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> release(path, CoTaskMemFree);
        saveImageFile(image, path ? std::filesystem::path(path) : std::filesystem::path{});
        return ExportResult::Complete;
    }
    const auto bytes = encodePng(image);
    const auto size = 4 * image.data.size();
    Block png(bytes.size()), dib(sizeof(BITMAPINFOHEADER) + size), v5(sizeof(BITMAPV5HEADER) + size);
    memcpy(png.lock(), bytes.data(), bytes.size());
    GlobalUnlock(png.h);
    auto *v = static_cast<BITMAPV5HEADER *>(v5.lock());
    *v = {};
    v->bV5Size = sizeof(*v);
    v->bV5Width = image.w;
    v->bV5Height = -image.h;
    v->bV5Planes = 1;
    v->bV5BitCount = 32;
    v->bV5Compression = BI_BITFIELDS;
    v->bV5SizeImage = DWORD(size);
    v->bV5RedMask = 0x00ff0000;
    v->bV5GreenMask = 0x0000ff00;
    v->bV5BlueMask = 0x000000ff;
    v->bV5AlphaMask = 0xff000000;
    v->bV5CSType = LCS_sRGB;
    v->bV5Intent = LCS_GM_IMAGES;
    memcpy(v + 1, image.data.data(), size);
    GlobalUnlock(v5.h);
    auto *header = static_cast<BITMAPINFOHEADER *>(dib.lock());
    *header = {};
    header->biSize = sizeof(*header);
    header->biWidth = image.w;
    header->biHeight = image.h;
    header->biBitCount = 32;
    header->biPlanes = 1;
    Pixel *dst = reinterpret_cast<Pixel *>(header + 1);
    for (int y = image.h - 1; y >= 0; --y) {
        std::transform(image.row(y), image.row(y) + image.w, dst, opaque);
        dst += image.w;
    }
    BITMAPINFO bmi{};
    bmi.bmiHeader = *header;
    void *bits{};
    std::unique_ptr<std::remove_pointer_t<HBITMAP>, decltype(&DeleteObject)> bitmap(
        CreateDIBSection(nullptr, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0), DeleteObject);
    if (bitmap && bits) memcpy(bits, header + 1, size);
    GlobalUnlock(dib.h);
    UINT format = clipboard.registerFormat(L"PNG");
    std::unique_lock clipLock(foundation::process_clipboard_mutex(), std::try_to_lock);
    if (!clipLock || !wnd || !clipboard.open(wnd))
        throw std::runtime_error("Clipboard busy");
    // Prefer PNG for alpha-aware readers. Never clear a successful transfer on partial failure.
    const bool cleared = clipboard.empty() != FALSE;
    const bool hasPng = cleared && png.publish(clipboard, format);
    const bool hasV5 = cleared && v5.publish(clipboard, CF_DIBV5);
    const bool hasDib = cleared && dib.publish(clipboard, CF_DIB);
    const bool hasBitmap = cleared && bitmap && bits && clipboard.set(CF_BITMAP, bitmap.get());
    if (hasBitmap) bitmap.release();
    clipboard.close();
    const bool anyBitmap = hasDib || hasV5 || hasBitmap;
    if (!hasPng && !anyBitmap)
        throw std::runtime_error("Clipboard unavailable");
    if (!hasPng) return ExportResult::DibOnly;
    if (!anyBitmap) return ExportResult::PngOnly;
    return ExportResult::Complete;
}
} // namespace coop::capture_snip
