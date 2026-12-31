// Purpose: format gates, focus-preserving delivery and native OLE drag
// Entry: capture, deliver
// Layer: L4
// Thread: STA with a Windows message pump
// Ownership: clipboard open scope, transfer HGLOBAL only on success
// License: GPL-3.0
#include "native.h"
#include "png.h"
#include <shlobj.h>
#include <shellapi.h>
#include <chrono>
#include <cstring>

namespace coop::clipboard_input {
using foundation::ComPtr;
namespace {
struct Formats {
    UINT exclude = RegisterClipboardFormatW(L"ExcludeClipboardContentFromMonitorProcessing");
    UINT history = RegisterClipboardFormatW(L"CanIncludeInClipboardHistory");
    UINT png = RegisterClipboardFormatW(L"PNG");
    UINT html = RegisterClipboardFormatW(L"HTML Format");
    UINT rtf = RegisterClipboardFormatW(L"Rich Text Format");
};
const Formats& formats() {
    static const Formats f;
    check(f.exclude && f.history && f.png && f.html && f.rtf);
    return f;
}
struct Open {
    std::unique_lock<std::recursive_mutex> guard{foundation::process_clipboard_mutex(), std::defer_lock};
    bool ok{};
    explicit Open(HWND hwnd, CaptureIntent intent = CaptureIntent::Action) {
        if (intent == CaptureIntent::Monitor) {
            if (!guard.try_lock()) return;
            ok = openClipboardFenced(hwnd);
            if (!ok) guard.unlock();
        } else {
            ok = openForActionLocked(hwnd, guard);
        }
    }
    void close() noexcept {
        if (std::exchange(ok, false)) {
            closeClipboardFenced();
            if (guard.owns_lock()) guard.unlock();
        }
    }
    ~Open() { close(); }
};
struct Locked {
    HGLOBAL handle;
    size_t size;
    const void* ptr;
    explicit Locked(UINT format) : handle(GetClipboardData(format)),
        size(handle ? GlobalSize(handle) : 0), ptr(size && size <= maxBlob ? GlobalLock(handle) : nullptr) {}
    ~Locked() { if (ptr) GlobalUnlock(handle); }
};
using Memory = std::unique_ptr<std::remove_pointer_t<HGLOBAL>, decltype(&GlobalFree)>;
Memory memory(const void* p, size_t n) {
    Memory block(GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, n), GlobalFree);
    check(!!block);
    auto* dst = GlobalLock(block.get());
    check(dst != nullptr);
    std::memcpy(dst, p, n);
    GlobalUnlock(block.get());
    return block;
}
std::pair<UINT,Memory> materialize(const Clip& c) {
    require(!c.bytes.empty() && c.bytes.size() <= maxBlob);
    if (c.kind == "text") {
        auto w = detail::utf8ToUtf16(c.bytes);
        require(!w.empty() && w.find(L'\0') == w.npos);
        return {CF_UNICODETEXT, memory(w.c_str(), (w.size() + 1) * sizeof(wchar_t))};
    }
    if (c.kind == "html" || c.kind == "rtf")
        return {c.kind == "html" ? formats().html : formats().rtf, memory(c.bytes.data(), c.bytes.size())};
    require(c.kind == "files" || c.kind == "dib" || c.kind == "png");
    const UINT fmt = c.kind == "files" ? CF_HDROP : c.kind == "dib" ? CF_DIB : formats().png;
    return {fmt, memory(c.bytes.data(), c.bytes.size())};
}
bool publish(HWND owner, const Clip& clip) {
    std::vector<std::pair<UINT,Memory>> parts;
    std::optional<PngBitmaps> image;
    const auto add = [&](UINT format, const std::string& bytes) {
        if (!bytes.empty()) parts.emplace_back(format, memory(bytes.data(), bytes.size()));
    };
    add(formats().html, clip.html);
    add(formats().rtf, clip.rtf);
    parts.push_back(materialize(clip));
    if (clip.kind == "png") {
        image.emplace(clip.bytes);
        add(CF_DIBV5, image->v5);
        add(CF_DIB, image->dib);
    }
    const DWORD marker = 1;
    auto exclude = memory(&marker, sizeof(marker));
    const UINT tag = formats().exclude;
    Open open(owner);
    if (!open.ok || !EmptyClipboard() || !setClipboardExplicit(tag, exclude.get())) return false;
    exclude.release();
    for (auto& [fmt, data] : parts) {
        if (!setClipboardExplicit(fmt, data.get())) return false;
        data.release();
    }
    if (image) {
        if (!setClipboardExplicit(CF_BITMAP, image->bitmap)) return false;
        image->bitmap = nullptr;
    }
    return true;
}
std::string shortText(std::wstring_view text) {
    return detail::utf16ToUtf8(detail::truncateSafeUtf16(text, 256));
}
class Source final : public IDropSource {
    ULONG refs = 1;
public:
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** out) noexcept override {
        if (!out) return E_POINTER;
        *out = nullptr;
        if (iid != IID_IUnknown && iid != IID_IDropSource) return E_NOINTERFACE;
        *out = static_cast<IDropSource*>(this);
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() noexcept override { return ++refs; }
    ULONG STDMETHODCALLTYPE Release() noexcept override {
        const auto n = --refs;
        if (!n) delete this;
        return n;
    }
    HRESULT STDMETHODCALLTYPE QueryContinueDrag(BOOL escape, DWORD state) noexcept override {
        if (escape || (state & MK_RBUTTON)) return DRAGDROP_S_CANCEL;
        return (state & MK_LBUTTON) ? S_OK : DRAGDROP_S_DROP;
    }
    HRESULT STDMETHODCALLTYPE GiveFeedback(DWORD) noexcept override { return DRAGDROP_S_USEDEFAULTCURSORS; }
};
struct Ole {
    HRESULT hr = OleInitialize(nullptr);
    ~Ole() { if (SUCCEEDED(hr)) OleUninitialize(); }
};
}
bool blocked(std::wstring_view image) {
    image.remove_prefix(image.find_last_of(L"/\\") + 1);
    if (image.size() > 4 && !_wcsnicmp(image.data() + image.size() - 4, L".exe", 4)) image.remove_suffix(4);
    constexpr std::wstring_view names[] = {L"keepass",L"keepass2",L"keepassxc",L"keepassxc-cli",L"1password",
        L"bitwarden",L"bitwarden desktop",L"enpass",L"enpass-beta",L"lastpass",L"roboform",L"dashlane",
        L"dashlane-cli",L"mstsc",L"credentialuibroker",L"consent",L"keepassium",L"protonpass",L"proton pass",
        L"1password-beta",L"keepassx",L"keeperpasswordmanager",L"keeper password manager",L"nordpass",
        L"nordpass-beta",L"safeincloud",L"passwordsafe",L"pwsafe"};
    for (auto name : names)
        if (image.size() == name.size() && !_wcsnicmp(image.data(), name.data(), name.size())) return true;
    return false;
}
bool sensitive(HWND hwnd) {
    DWORD pid{};
    if (!hwnd || !GetWindowThreadProcessId(hwnd, &pid) || !pid) return true;
    foundation::UniqueHandle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid));
    wchar_t path[2048]{};
    DWORD n = static_cast<DWORD>(std::size(path));
    return !process || !QueryFullProcessImageNameW(process.get(), 0, path, &n) || blocked({path, n});
}
bool nativeEdit(HWND hwnd) {
    wchar_t name[80]{};
    return GetClassNameW(hwnd, name, static_cast<int>(std::size(name))) &&
        (!_wcsicmp(name, L"Edit") || !_wcsnicmp(name, L"RichEdit", 8));
}
bool unmaskedEdit(HWND hwnd) {
    if (!nativeEdit(hwnd) || (GetWindowLongPtrW(hwnd, GWL_STYLE) & ES_PASSWORD)) return false;
    DWORD_PTR mask{};
    return SendMessageTimeoutW(hwnd, EM_GETPASSWORDCHAR, 0, 0, SMTO_ABORTIFHUNG | SMTO_BLOCK, 100, &mask) && !mask;
}
bool ordinaryEdit(HWND hwnd) {
    return unmaskedEdit(hwnd) && !(GetWindowLongPtrW(hwnd, GWL_STYLE) & ES_READONLY);
}
bool replaceSelection(HWND hwnd, const std::wstring& text) {
    DWORD_PTR unused{};
    return ordinaryEdit(hwnd) && SendMessageTimeoutW(hwnd, EM_REPLACESEL, TRUE,
        reinterpret_cast<LPARAM>(text.c_str()), SMTO_ABORTIFHUNG | SMTO_BLOCK, 200, &unused);
}
bool focused(const Target& t) noexcept {
    DWORD pid{}, child{};
    GUITHREADINFO gui{sizeof(gui)};
    return t && GetForegroundWindow() == t.window &&
           GetWindowThreadProcessId(t.window, &pid) == t.thread && pid == t.process &&
           GetGUIThreadInfo(t.thread, &gui) && gui.hwndFocus == t.focus &&
           (!t.focus || (GetWindowThreadProcessId(t.focus, &child) == t.focus_thread && child == t.focus_process));
}
bool hideDrawer() {
    wchar_t exe[32768]{};
    const auto n = GetModuleFileNameW(nullptr, exe, 32768);
    if (!n || n >= 32768) return false;
    const auto shell = std::filesystem::path(exe).parent_path() / L"CoopTools_GpuiShell.exe";
    HWND h{};
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(20);
    while ((h = FindWindowExW(nullptr, h, nullptr, nullptr))) {
        if (!IsWindowVisible(h)) continue;
        DWORD pid{};
        if (!GetWindowThreadProcessId(h, &pid) || pid == GetCurrentProcessId()) continue;
        if (!GetPropW(h, L"CoopTools.ClipboardDrawer")) {
            // Compatibility with shells predating the locale-independent marker.
            wchar_t title[64]{};
            if (!GetWindowTextW(h, title, static_cast<int>(std::size(title))) ||
                std::wstring_view(title) != L"Co-op Tools · 剪贴板时间轴") continue;
        }
        foundation::UniqueHandle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid));
        DWORD length = 32768;
        if (!process || !QueryFullProcessImageNameW(process.get(), 0, exe, &length) ||
            _wcsicmp(exe, shell.c_str())) continue;
        if (!ShowWindowAsync(h, SW_HIDE)) return !IsWindowVisible(h);
        while (IsWindowVisible(h) && std::chrono::steady_clock::now() < deadline) SwitchToThread();
        return !IsWindowVisible(h);
    }
    return true;
}
Capture capture(HWND owner, bool textOnly, CaptureIntent intent) {
    const auto& f = formats();
    const auto present = [](const wchar_t* name) {
        const UINT id = RegisterClipboardFormatW(name);
        check(id != 0);
        return IsClipboardFormatAvailable(id) != FALSE;
    };
    // Never lock the clipboard while querying another process or waiting for
    // EM_GETPASSWORDCHAR. Recheck the identity and the markers under the lock.
    const auto serial = GetClipboardSequenceNumber();
    const auto source = GetClipboardOwner();
    if (monitorExcluded(present) || sensitive(source) ||
        (nativeEdit(source) && !unmaskedEdit(source))) return {};
    GUITHREADINFO info{sizeof(info)};
    const auto thread = GetWindowThreadProcessId(source, nullptr);
    if (!thread || (GetGUIThreadInfo(thread, &info) && nativeEdit(info.hwndFocus) &&
                    !unmaskedEdit(info.hwndFocus))) return {};
    Open open(owner, intent);
    if (!open.ok || serial != GetClipboardSequenceNumber() || GetClipboardOwner() != source)
        return {true, {}};
    const auto flagValue = [&]() -> DWORD {
        Locked flag(f.history);
        if (!flag.ptr || flag.size < sizeof(DWORD)) return 0;
        return *static_cast<const DWORD*>(flag.ptr);
    };
    if (!monitorAllowed(present, [&] {
        GUITHREADINFO current{sizeof(current)};
        return GetWindowThreadProcessId(source, nullptr) != thread ||
            (GetGUIThreadInfo(thread, &current) && current.hwndFocus != info.hwndFocus);
    }, flagValue)) return {};
    if (!textOnly && IsClipboardFormatAvailable(CF_HDROP)) {
        Locked files(CF_HDROP);
        if (!files.ptr || files.size < sizeof(DROPFILES)) return {};
        const auto* d = static_cast<const DROPFILES*>(files.ptr);
        const auto* raw = static_cast<const char*>(files.ptr);
        if (d->pFiles < sizeof(DROPFILES) || d->pFiles >= files.size || !d->fWide || d->pFiles % 2) return {};
        const auto* paths = reinterpret_cast<const wchar_t*>(raw + d->pFiles);
        const size_t n = (files.size - d->pFiles) / 2;
        size_t end = 0;
        uint32_t count = 1;
        while (end + 1 < n && (paths[end] || paths[end+1])) {
            if (!paths[end]) ++count;
            ++end;
        }
        if (end + 1 >= n || !paths[0]) return {};
        return {false, Clip{"files", "Files", {raw, d->pFiles + 2 * (end + 2)}, {}, {}, count}};
    }
    auto readRich = [&](UINT id) -> std::string {
        if (textOnly || !IsClipboardFormatAvailable(id)) return {};
        Locked part(id);
        if (!part.ptr) return {};
        const auto* bytes = static_cast<const char*>(part.ptr);
        return {bytes, part.size};
    };
    auto html = readRich(f.html), rtf = readRich(f.rtf);
    if (IsClipboardFormatAvailable(CF_UNICODETEXT)) {
        std::wstring text;
        {
            Locked value(CF_UNICODETEXT);
            if (!value.ptr) return {};
            const auto* p = static_cast<const wchar_t*>(value.ptr);
            const auto n = wcsnlen_s(p, value.size / sizeof(wchar_t));
            if (!n || n >= value.size / sizeof(wchar_t)) return {};
            text.assign(p, n);
        }
        open.close();
        auto bytes = detail::utf16ToUtf8(text);
        if (bytes.size() > maxBlob) return {};
        return {false, Clip{"text", shortText(text), std::move(bytes),
                            std::move(html), std::move(rtf)}};
    }
    if (textOnly) return {};
    if (!html.empty()) return {false, Clip{"html", "HTML", std::move(html), {}, std::move(rtf)}};
    if (!rtf.empty()) return {false, Clip{"rtf", "RTF", std::move(rtf)}};
    const UINT fmt = IsClipboardFormatAvailable(f.png) ? f.png : CF_DIB;
    if (!IsClipboardFormatAvailable(fmt)) return {};
    Locked image(fmt);
    if (!image.ptr || image.size < (fmt == CF_DIB ? sizeof(BITMAPINFOHEADER) : 8u)) return {};
    const auto* raw = static_cast<const char*>(image.ptr);
    if (fmt == f.png && std::memcmp(raw, "\x89PNG\r\n\x1a\n", 8)) return {};
    return {false, Clip{fmt == f.png ? "png" : "dib", fmt == f.png ? "PNG" : "DIB", {raw, image.size}}};
}
HRESULT dragData(const Clip& c, IDataObject** result) {
    if (!result) return E_POINTER;
    *result = nullptr;
    auto [type, mem] = materialize(c);
    ComPtr<IDataObject> obj;
    auto hr = SHCreateDataObject(nullptr, 0, nullptr, nullptr, IID_PPV_ARGS(&obj));
    if (FAILED(hr)) return hr;
    FORMATETC fmt{static_cast<CLIPFORMAT>(type), nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
    STGMEDIUM medium{};
    medium.tymed = TYMED_HGLOBAL;
    medium.hGlobal = mem.get();
    hr = obj->SetData(&fmt, &medium, TRUE);
    if (SUCCEEDED(hr)) {
        mem.release();
        *result = obj.Detach();
    }
    return hr;
}
Status deliver(HWND owner, const Target& target, const Clip& clip, std::string_view op) {
    if (op == "drag") {
        if (!(GetAsyncKeyState(VK_LBUTTON) & 0x8000)) return Status::Busy;
        Ole init;
        ComPtr<IDataObject> data;
        if (FAILED(init.hr) || FAILED(dragData(clip, &data))) return Status::Failed;
        ComPtr<IDropSource> source;
        source.Attach(new Source);
        DWORD effect{};
        const auto hr = DoDragDrop(data.Get(), source.Get(), DROPEFFECT_COPY, &effect);
        return hr == DRAGDROP_S_DROP && (effect & DROPEFFECT_COPY) ? Status::Ok : Status::Failed;
    }
    Ole apartment;
    if (op == "copy") return publish(owner, clip) ? Status::Ok : Status::Failed;
    static thread_local platform_win::HeldKeyLedger held;
    if (!target || sensitive(target.window) || (target.focus && sensitive(target.focus)) ||
        !held.ReleaseAllHeldKeys() || !platform_win::RestoreFocusAndSettle(target, &held)) return Status::Busy;
    if (nativeEdit(target.focus)) {
        if (!ordinaryEdit(target.focus)) return Status::Unsupported;
        if (clip.kind == "text" && (!_wcsicmp(target.focus_class, L"Edit") ||
                                    (clip.html.empty() && clip.rtf.empty()))) {
            auto text = detail::utf8ToUtf16(clip.bytes);
            // Cross-process EM_REPLACESEL (200 ms timeout) times out or hits EM_LIMITTEXT
            // on large payloads (e.g. 10 MiB); route large text via clipboard paste shortcut.
            if (text.size() <= 65536u) {
                if ((op == "queue" || op == "paste") && !publish(owner, clip)) return Status::Failed;
                return focused(target) && replaceSelection(target.focus, text) ? Status::Ok : Status::Failed;
            }
        }
    }
    return publish(owner, clip) && platform_win::SendPasteShortcut(target, held) ? Status::Ok : Status::Failed;
}
}
