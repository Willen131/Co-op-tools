// Purpose: Remote desktop anti-stuck-modifier engine, IME sanitizer and hotkey tunnel
// Entry: RemoteMasterEngine
// Layer: L4 file_dialog (private)
// Thread: Atomics safe for hook path; UI/caller thread for IME/reconcile
// Ownership: Owned state; ComPtr for IVirtualDesktopManager; zero bare Release()
// License: GPL-3.0
#include "remote_master.h"
#include "dialog_policy.h"
#include <coop/foundation.h>
#include <dwmapi.h>
#include <imm.h>
#include <shobjidl.h>
#include <wrl/client.h>
#include <algorithm>
#include <cctype>
#include <charconv>

#ifndef IMC_SETOPENSTATUS
#define IMC_SETOPENSTATUS 0x0006
#endif

namespace coop::file_dialog::detail {
namespace {
using Microsoft::WRL::ComPtr;

std::string toLowerAscii(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (char c : s) out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
    return out;
}

uint64_t packShortcut(const ParsedEmergencyShortcut& s) noexcept {
    uint64_t p = 0;
    if (s.valid) p |= (1ULL << 0);
    if (s.ctrl)  p |= (1ULL << 1);
    if (s.alt)   p |= (1ULL << 2);
    if (s.shift) p |= (1ULL << 3);
    if (s.win)   p |= (1ULL << 4);
    p |= (static_cast<uint64_t>(s.vk) << 8);
    return p;
}

ParsedEmergencyShortcut unpackShortcut(uint64_t p) noexcept {
    ParsedEmergencyShortcut s;
    s.valid = (p & (1ULL << 0)) != 0;
    s.ctrl  = (p & (1ULL << 1)) != 0;
    s.alt   = (p & (1ULL << 2)) != 0;
    s.shift = (p & (1ULL << 3)) != 0;
    s.win   = (p & (1ULL << 4)) != 0;
    s.vk    = static_cast<UINT>((p >> 8) & 0xFFFFFFFFULL);
    return s;
}

HKL findEnglishLayout() noexcept {
    const int count = GetKeyboardLayoutList(0, nullptr);
    if (count <= 0) return nullptr;
    std::vector<HKL> list(static_cast<size_t>(count), nullptr);
    const int got = GetKeyboardLayoutList(count, list.data());
    HKL fallback = nullptr;
    for (int i = 0; i < got; ++i) {
        const LANGID id = LOWORD(HandleToUlong(list[static_cast<size_t>(i)]));
        if (id == MAKELANGID(LANG_ENGLISH, SUBLANG_ENGLISH_US)) return list[static_cast<size_t>(i)];
        if (!fallback && PRIMARYLANGID(id) == LANG_ENGLISH) fallback = list[static_cast<size_t>(i)];
    }
    return fallback;
}
} // namespace

RemoteMasterEngine::RemoteMasterEngine() {
    parsedShortcut_ = parseEmergencyShortcut(settings_.emergencyShortcut);
    syncAtomicsLocked();
}

void RemoteMasterEngine::syncAtomicsLocked() noexcept {
    enabled_.store(settings_.enabled, std::memory_order_release);
    hotkeyTunnel_.store(settings_.hotkeyTunnelEnabled, std::memory_order_release);
    emergencyFlush_.store(settings_.emergencyFlushEnabled, std::memory_order_release);
    doubleRightCtrl_.store(settings_.doubleRightCtrlTrigger, std::memory_order_release);
    imeSanitizer_.store(settings_.imeSanitizerEnabled, std::memory_order_release);
    packedShortcut_.store(packShortcut(parsedShortcut_), std::memory_order_release);
}

RemoteMasterSettings RemoteMasterEngine::getSettings() const {
    std::lock_guard lock(mutex_);
    return settings_;
}

void RemoteMasterEngine::updateSettings(const RemoteMasterSettings& settings) {
    std::lock_guard lock(mutex_);
    settings_ = settings;
    parsedShortcut_ = parseEmergencyShortcut(settings_.emergencyShortcut);
    syncAtomicsLocked();
    if (!settings_.enabled) {
        const HWND prev = activeRemoteHwnd_.exchange(nullptr, std::memory_order_release);
        isRemoteForeground_.store(false, std::memory_order_release);
        activeIsRawInput_.store(false, std::memory_order_release);
        winKeyDown_.store(false, std::memory_order_release);
        if (prev || imeSanitized_.load(std::memory_order_acquire)) onRemoteLoss(prev);
    }
}

ParsedEmergencyShortcut RemoteMasterEngine::getParsedEmergencyShortcut() const {
    std::lock_guard lock(mutex_);
    return parsedShortcut_;
}

LPARAM RemoteMasterEngine::makeKeyLParam(DWORD scanCode, bool isExtended, bool isKeyUp,
                                         bool isAltDown, bool isRepeat) noexcept {
    LPARAM lp = 1;
    lp |= (static_cast<LPARAM>(scanCode & 0xFFu) << 16);
    if (isExtended) lp |= (1LL << 24);
    if (isAltDown)  lp |= (1LL << 29);
    if (isRepeat || isKeyUp) lp |= (1LL << 30);
    if (isKeyUp)    lp |= (1LL << 31);
    return lp;
}

bool RemoteMasterEngine::isRemoteProcessOrClass(std::wstring_view processName,
                                                std::wstring_view className,
                                                const std::vector<std::string>& targetProcesses,
                                                const std::vector<std::string>& targetClasses) {
    const std::wstring procLow = toLowerInvariantW(processName);
    const std::wstring clsLow = toLowerInvariantW(className);
    if (!procLow.empty()) {
        for (const auto& tp : targetProcesses) {
            const std::wstring t = toLowerInvariantW(utf8ToWide(tp));
            if (!t.empty() && procLow == t) return true;
        }
    }
    if (!clsLow.empty()) {
        for (const auto& tc : targetClasses) {
            const std::wstring t = toLowerInvariantW(utf8ToWide(tc));
            if (!t.empty() && clsLow.find(t) != std::wstring::npos) return true;
        }
    }
    return false;
}

bool RemoteMasterEngine::isWslgProxyProcessOrWindow(std::wstring_view processImagePath,
                                                    std::wstring_view className,
                                                    std::wstring_view windowTitle) noexcept {
    if (processImagePath.empty() && className.empty() && windowTitle.empty()) return false;
    auto containsI = [](std::wstring_view hay, std::wstring_view needle) noexcept -> bool {
        if (needle.empty() || hay.size() < needle.size()) return false;
        for (size_t i = 0; i + needle.size() <= hay.size(); ++i) {
            bool eq = true;
            for (size_t j = 0; j < needle.size(); ++j) {
                if (foldUnicodeLowerInvariant(hay[i + j]) != foldUnicodeLowerInvariant(needle[j])) {
                    eq = false;
                    break;
                }
            }
            if (eq) return true;
        }
        return false;
    };
    if (containsI(processImagePath, L"\\wsl\\msrdc.exe") ||
        containsI(processImagePath, L"\\wslg\\")) {
        return true;
    }
    if (containsI(className, L"RAIL_WINDOW") && containsI(processImagePath, L"msrdc.exe")) return true;
    return containsI(windowTitle, L"(Ubuntu)") && containsI(processImagePath, L"msrdc.exe");
}

bool RemoteMasterEngine::isRawInputRemoteClient(std::string_view processName,
                                                std::wstring_view className) noexcept {
    const std::string p = toLowerAscii(processName);
    if (p == "parsec.exe" || p == "parsecd.exe" || p == "moonlight.exe" ||
        p == "vmware.exe" || p == "vmware-vmx.exe" || p == "vmware-remotemks.exe" ||
        p == "virtualboxvm.exe" || p == "vmconnect.exe") {
        return true;
    }
    return className == L"MKSEmbedded" || className == L"VMUIFrame";
}

bool RemoteMasterEngine::isWindowCloakedOrOffCurrentDesktop(DWORD dwmCloaked,
                                                            bool onCurrentVirtualDesktop) noexcept {
    return dwmCloaked != 0 || !onCurrentVirtualDesktop;
}

bool RemoteMasterEngine::isWindowCloakedOrOffCurrentDesktop(HWND hwnd) noexcept {
    if (!hwnd || !IsWindow(hwnd)) return true;
    const HWND root = GetAncestor(hwnd, GA_ROOT);
    const HWND check = root ? root : hwnd;
    DWORD cloaked = 0;
    if (SUCCEEDED(DwmGetWindowAttribute(check, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked != 0) {
        return true;
    }
    ComPtr<IVirtualDesktopManager> vdm;
    if (SUCCEEDED(CoCreateInstance(CLSID_VirtualDesktopManager, nullptr, CLSCTX_INPROC_SERVER,
                                   IID_PPV_ARGS(&vdm))) && vdm) {
        BOOL onCurrent = TRUE;
        if (SUCCEEDED(vdm->IsWindowOnCurrentVirtualDesktop(check, &onCurrent)) && !onCurrent) {
            return true;
        }
    }
    return false;
}

std::vector<INPUT> RemoteMasterEngine::buildEmergencyFlushInputs() {
    std::vector<INPUT> inputs;
    inputs.reserve(11);
    static constexpr struct { WORD vk; WORD scan; DWORD ext; } kMods[8] = {
        {VK_LCONTROL, 0x1D, 0},
        {VK_RCONTROL, 0x1D, KEYEVENTF_EXTENDEDKEY},
        {VK_LMENU,    0x38, 0},
        {VK_RMENU,    0x38, KEYEVENTF_EXTENDEDKEY},
        {VK_LSHIFT,   0x2A, 0},
        {VK_RSHIFT,   0x36, 0},
        {VK_LWIN,     0x5B, KEYEVENTF_EXTENDEDKEY},
        {VK_RWIN,     0x5C, KEYEVENTF_EXTENDEDKEY},
    };
    for (const auto& m : kMods) {
        INPUT inp{};
        inp.type = INPUT_KEYBOARD;
        inp.ki.wVk = m.vk;
        inp.ki.wScan = m.scan;
        inp.ki.dwFlags = KEYEVENTF_KEYUP | m.ext;
        inputs.push_back(inp);
    }
    for (DWORD flag : {MOUSEEVENTF_LEFTUP, MOUSEEVENTF_RIGHTUP, MOUSEEVENTF_MIDDLEUP}) {
        INPUT inp{};
        inp.type = INPUT_MOUSE;
        inp.mi.dwFlags = flag;
        inputs.push_back(inp);
    }
    return inputs;
}

ParsedEmergencyShortcut RemoteMasterEngine::parseEmergencyShortcut(std::string_view str) {
    ParsedEmergencyShortcut res{};
    size_t pos = 0;
    while (pos <= str.size()) {
        const size_t plus = str.find('+', pos);
        std::string tok(plus == std::string_view::npos ? str.substr(pos) : str.substr(pos, plus - pos));
        size_t first = 0;
        while (first < tok.size() && static_cast<unsigned char>(tok[first]) <= ' ') ++first;
        tok.erase(0,first);
        while (!tok.empty() && static_cast<unsigned char>(tok.back()) <= ' ') tok.pop_back();
        const std::string low = toLowerAscii(tok);
        if (low == "ctrl" || low == "control") res.ctrl = true;
        else if (low == "alt" || low == "menu") res.alt = true;
        else if (low == "shift") res.shift = true;
        else if (low == "win" || low == "meta") res.win = true;
        else if (low == "backspace" || low == "back") res.vk = VK_BACK;
        else if (low == "end") res.vk = VK_END;
        else if (low == "home") res.vk = VK_HOME;
        else if (low == "esc" || low == "escape") res.vk = VK_ESCAPE;
        else if (low == "delete" || low == "del") res.vk = VK_DELETE;
        else if (low.size() >= 2 && low[0] == 'f') {
            int n = 0;
            const auto [ptr, ec] = std::from_chars(low.data() + 1, low.data() + low.size(), n);
            if (ec == std::errc{} && ptr == low.data() + low.size() && n >= 1 && n <= 24) {
                res.vk = static_cast<UINT>(VK_F1 + n - 1);
            }
        } else if (low.size() == 1 && std::isalnum(static_cast<unsigned char>(low[0]))) {
            res.vk = static_cast<UINT>(std::toupper(static_cast<unsigned char>(low[0])));
        }
        if (plus == std::string_view::npos) break;
        pos = plus + 1;
    }
    res.valid = res.vk != 0 && (res.ctrl || res.alt || res.shift || res.win);
    return res;
}

bool RemoteMasterEngine::checkWindowIsRemote(HWND hwnd, std::string* outProc, bool* outRawInput) {
    if (outProc) outProc->clear();
    if (outRawInput) *outRawInput = false;
    if (!hwnd || !IsWindow(hwnd) || isWindowCloakedOrOffCurrentDesktop(hwnd)) return false;
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid == 0 || pid == GetCurrentProcessId()) return false;
    wchar_t cls[128]{};
    GetClassNameW(hwnd, cls, static_cast<int>(std::size(cls)));
    wchar_t title[256]{};
    GetWindowTextW(hwnd, title, static_cast<int>(std::size(title)));
    std::wstring path;
    if (HANDLE raw = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid)) {
        foundation::UniqueHandle h(raw);
        path.resize(1024);
        DWORD len = static_cast<DWORD>(path.size());
        if (QueryFullProcessImageNameW(h.get(), 0, path.data(), &len)) path.resize(len);
        else path.clear();
    }
    if (isWslgProxyProcessOrWindow(path, cls, title)) return false;
    const size_t sep = path.find_last_of(L"\\/");
    const std::wstring_view procName = sep == std::wstring::npos ? std::wstring_view(path) : std::wstring_view(path).substr(sep + 1);
    std::vector<std::string> procs, classes;
    {
        std::lock_guard lock(mutex_);
        procs = settings_.targetProcesses;
        classes = settings_.targetClasses;
    }
    if (!isRemoteProcessOrClass(procName, cls, procs, classes)) return false;
    const std::string procUtf8 = wideToUtf8(procName);
    if (outProc) *outProc = procUtf8;
    if (outRawInput) *outRawInput = isRawInputRemoteClient(procUtf8, cls);
    return true;
}

void RemoteMasterEngine::onRemoteGain(HWND hwnd) {
    if (!imeSanitizer_.load(std::memory_order_acquire) || !hwnd || !IsWindow(hwnd)) return;
    if (imeSanitized_.load(std::memory_order_acquire)) return;
    const DWORD tid = GetWindowThreadProcessId(hwnd, nullptr);
    savedHkl_.store(GetKeyboardLayout(tid), std::memory_order_release);
    if (HKL en = findEnglishLayout()) {
        PostMessageW(hwnd, WM_INPUTLANGCHANGEREQUEST, 0, reinterpret_cast<LPARAM>(en));
        imeSanitized_.store(true, std::memory_order_release);
    }
}

void RemoteMasterEngine::onRemoteLoss(HWND hwnd) {
    if (!imeSanitized_.exchange(false, std::memory_order_acq_rel)) return;
    const HKL restore = savedHkl_.exchange(nullptr, std::memory_order_acq_rel);
    if (!restore) return;
    auto sendRestore = [&](HWND w) noexcept {
        if (w && IsWindow(w)) {
            PostMessageW(w, WM_INPUTLANGCHANGEREQUEST, 0, reinterpret_cast<LPARAM>(restore));
            if (PRIMARYLANGID(LOWORD(HandleToUlong(restore))) != LANG_ENGLISH) {
                if (HWND ime = ImmGetDefaultIMEWnd(w); ime && IsWindow(ime)) {
                    PostMessageW(ime, WM_IME_CONTROL, IMC_SETOPENSTATUS, 1);
                }
            }
        }
    };
    sendRestore(hwnd);
    if (HWND fg = GetForegroundWindow(); fg && fg != hwnd) sendRestore(fg);
}

void RemoteMasterEngine::reconcileForegroundState() {
    if (mockActive_.load(std::memory_order_acquire)) return;
    if (!enabled_.load(std::memory_order_acquire)) {
        resetAllState();
        return;
    }
    HWND fg = GetForegroundWindow();
    std::string proc;
    bool raw = false;
    const bool isRem = checkWindowIsRemote(fg, &proc, &raw);
    activeIsRawInput_.store(isRem && raw, std::memory_order_release);
    const bool prevRem = isRemoteForeground_.exchange(isRem, std::memory_order_release);
    const HWND prevHwnd = activeRemoteHwnd_.exchange(isRem ? fg : nullptr, std::memory_order_release);
    if (isRem) {
        lastRemoteHwnd_.store(fg, std::memory_order_release);
        if (!prevRem || prevHwnd != fg) onRemoteGain(fg);
    } else if (prevRem || prevHwnd || imeSanitized_.load(std::memory_order_acquire)) {
        onRemoteLoss(prevHwnd);
    }
}

void RemoteMasterEngine::postKeyToTarget(HWND fg, UINT msg, DWORD vk, DWORD scanCode,
                                         bool isExtended, bool isAltDown) noexcept {
    if (!fg || !IsWindow(fg)) return;
    HWND target = fg;
    if (const DWORD tid = GetWindowThreadProcessId(fg, nullptr)) {
        GUITHREADINFO gti{sizeof(GUITHREADINFO)};
        if (GetGUIThreadInfo(tid, &gti) && gti.hwndFocus && IsWindow(gti.hwndFocus)) {
            target = gti.hwndFocus;
        }
    }
    const DWORD sc = scanCode ? scanCode : MapVirtualKeyW(vk, MAPVK_VK_TO_VSC);
    PostMessageW(target, msg, vk, makeKeyLParam(sc, isExtended, msg == WM_KEYUP || msg == WM_SYSKEYUP, isAltDown));
}

FlushReport RemoteMasterEngine::flushModifiers(HWND targetHwnd, bool manualRescue, bool dryRun) {
    FlushReport report{};
    report.dryRun = dryRun;
    winKeyDown_.store(false, std::memory_order_release);
    lastRightCtrlUpTick_.store(0, std::memory_order_release);
    otherKeySinceRightCtrl_.store(false, std::memory_order_release);

    if (mockActive_.load(std::memory_order_acquire)) {
        if (!manualRescue && !mockIsRemote_.load(std::memory_order_acquire)) return report;
        const auto all = buildEmergencyFlushInputs();
        report.executed = true;
        report.dryRun = true;
        report.targetWindow = mockHwnd_.load(std::memory_order_acquire);
        for (const auto& i : all) {
            if (i.type == INPUT_KEYBOARD) ++report.keyUpCount;
            else if (i.type == INPUT_MOUSE) ++report.mouseUpCount;
        }
        return report;
    }

    HWND target = nullptr;
    if (manualRescue) {
        HWND cand = targetHwnd ? targetHwnd : activeRemoteHwnd_.load(std::memory_order_acquire);
        if (!cand || !IsWindow(cand)) cand = lastRemoteHwnd_.load(std::memory_order_acquire);
        if (cand && IsWindow(cand)) {
            DWORD pid = 0;
            GetWindowThreadProcessId(cand, &pid);
            if (pid != 0 && pid != GetCurrentProcessId()) target = cand;
        }
    } else {
        HWND fg = GetForegroundWindow();
        const HWND act = activeRemoteHwnd_.load(std::memory_order_acquire);
        const bool fgRemote = fg && IsWindow(fg) && ((act && fg == act) || checkWindowIsRemote(fg, nullptr, nullptr));
        if (!fgRemote || (targetHwnd && targetHwnd != fg)) return report;
        target = fg;
    }
    report.targetWindow = target;
    report.executed = true;

    const bool lDown = (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0;
    const bool rDown = (GetAsyncKeyState(VK_RBUTTON) & 0x8000) != 0;
    const bool mDown = (GetAsyncKeyState(VK_MBUTTON) & 0x8000) != 0;
    auto all = buildEmergencyFlushInputs();
    std::vector<INPUT> active;
    active.reserve(all.size());
    for (const auto& inp : all) {
        if (inp.type == INPUT_MOUSE) {
            if ((inp.mi.dwFlags & MOUSEEVENTF_LEFTUP) && !lDown) continue;
            if ((inp.mi.dwFlags & MOUSEEVENTF_RIGHTUP) && !rDown) continue;
            if ((inp.mi.dwFlags & MOUSEEVENTF_MIDDLEUP) && !mDown) continue;
            ++report.mouseUpCount;
        } else {
            ++report.keyUpCount;
        }
        active.push_back(inp);
    }
    if (dryRun) return report;

    INPUT neutral[2]{};
    neutral[0].type = INPUT_KEYBOARD;
    neutral[0].ki.wVk = VK_F24;
    neutral[1].type = INPUT_KEYBOARD;
    neutral[1].ki.wVk = VK_F24;
    neutral[1].ki.dwFlags = KEYEVENTF_KEYUP;
    SendInput(2, neutral, sizeof(INPUT));
    if (!active.empty()) SendInput(static_cast<UINT>(active.size()), active.data(), sizeof(INPUT));

    if (target && IsWindow(target)) {
        static constexpr struct { UINT msg; DWORD vk; DWORD sc; bool ext; bool alt; } kMsgs[8] = {
            {WM_KEYUP, VK_LCONTROL, 0x1D, false, false}, {WM_KEYUP, VK_RCONTROL, 0x1D, true, false},
            {WM_SYSKEYUP, VK_LMENU, 0x38, false, true},  {WM_SYSKEYUP, VK_RMENU, 0x38, true, true},
            {WM_KEYUP, VK_LSHIFT, 0x2A, false, false},   {WM_KEYUP, VK_RSHIFT, 0x36, false, false},
            {WM_KEYUP, VK_LWIN, 0x5B, true, false},      {WM_KEYUP, VK_RWIN, 0x5C, true, false},
        };
        for (const auto& m : kMsgs) postKeyToTarget(target, m.msg, m.vk, m.sc, m.ext, m.alt);
    }
    return report;
}

bool RemoteMasterEngine::onLowLevelKeyboardEvent(const KBDLLHOOKSTRUCT& data, WPARAM wParam, bool dryRun) {
    if (!enabled_.load(std::memory_order_acquire)) return false;
    const DWORD vk = data.vkCode;
    const bool isUp = (wParam == WM_KEYUP || wParam == WM_SYSKEYUP);
    const bool isDown = (wParam == WM_KEYDOWN || wParam == WM_SYSKEYDOWN);
    const bool inRemote = mockActive_.load(std::memory_order_acquire)
                              ? mockIsRemote_.load(std::memory_order_acquire)
                              : isRemoteForeground_.load(std::memory_order_acquire);
    if (!inRemote) { lastRightCtrlUpTick_.store(0, std::memory_order_release); return false; }

    if (emergencyFlush_.load(std::memory_order_acquire)) {
        if (doubleRightCtrl_.load(std::memory_order_acquire)) {
            const bool isRCtrl = vk == VK_RCONTROL || (vk == VK_CONTROL && (data.flags & LLKHF_EXTENDED));
            if (isRCtrl && isUp) {
                const ULONGLONG now = GetTickCount64();
                const ULONGLONG last = lastRightCtrlUpTick_.load(std::memory_order_acquire);
                const bool other = otherKeySinceRightCtrl_.exchange(false, std::memory_order_acq_rel);
                if (last != 0 && !other && now >= last && (now - last) <= 400) {
                    lastRightCtrlUpTick_.store(0, std::memory_order_release);
                    flushModifiers(nullptr, false, dryRun);
                    return true;
                }
                lastRightCtrlUpTick_.store(now, std::memory_order_release);
            } else if (!isRCtrl && isDown) {
                otherKeySinceRightCtrl_.store(true, std::memory_order_release);
            }
        }
        const auto sc = unpackShortcut(packedShortcut_.load(std::memory_order_acquire));
        if (sc.valid && isDown && vk == sc.vk) {
            const bool ctrl = (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0;
            const bool alt = (GetAsyncKeyState(VK_MENU) & 0x8000) != 0;
            const bool shift = (GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0;
            const bool win = ((GetAsyncKeyState(VK_LWIN) | GetAsyncKeyState(VK_RWIN)) & 0x8000) != 0;
            if (ctrl == sc.ctrl && alt == sc.alt && shift == sc.shift && win == sc.win) {
                flushModifiers(nullptr, false, dryRun);
                return true;
            }
        }
    }
    if (!hotkeyTunnel_.load(std::memory_order_acquire) || activeIsRawInput_.load(std::memory_order_acquire)) {
        return false;
    }
    if (vk == VK_LWIN || vk == VK_RWIN) {
        winKeyDown_.store(isDown, std::memory_order_release);
        if (!dryRun) postKeyToTarget(activeRemoteHwnd_.load(std::memory_order_acquire),
                                     static_cast<UINT>(wParam), vk, data.scanCode, true, false);
        return true;
    }
    return false;
}

void RemoteMasterEngine::resetAllState() noexcept {
    const HWND prev = activeRemoteHwnd_.exchange(nullptr, std::memory_order_release);
    isRemoteForeground_.store(false, std::memory_order_release);
    activeIsRawInput_.store(false, std::memory_order_release);
    winKeyDown_.store(false, std::memory_order_release);
    lastRightCtrlUpTick_.store(0, std::memory_order_release);
    otherKeySinceRightCtrl_.store(false, std::memory_order_release);
    onRemoteLoss(prev);
}

void RemoteMasterEngine::setMockForeground(HWND hwnd, bool isRemote, std::string_view processName) {
    std::lock_guard lock(mutex_);
    mockActive_.store(true, std::memory_order_release);
    mockHwnd_.store(hwnd, std::memory_order_release);
    mockIsRemote_.store(isRemote, std::memory_order_release);
    mockProcessName_.assign(processName);
    isRemoteForeground_.store(isRemote, std::memory_order_release);
    activeRemoteHwnd_.store(isRemote ? hwnd : nullptr, std::memory_order_release);
    activeIsRawInput_.store(isRemote && isRawInputRemoteClient(processName), std::memory_order_release);
}

void RemoteMasterEngine::clearMockForeground() noexcept {
    std::lock_guard lock(mutex_);
    mockActive_.store(false, std::memory_order_release);
    mockHwnd_.store(nullptr, std::memory_order_release);
    mockIsRemote_.store(false, std::memory_order_release);
    mockProcessName_.clear();
    isRemoteForeground_.store(false, std::memory_order_release);
    activeRemoteHwnd_.store(nullptr, std::memory_order_release);
    activeIsRawInput_.store(false, std::memory_order_release);
}

} // namespace coop::file_dialog::detail
