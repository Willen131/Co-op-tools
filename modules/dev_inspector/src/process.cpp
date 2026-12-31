// Purpose: IPv4/v6 owner tables, local selection and handle-bound confirmation
// Entry: processes
// Layer: L4 dev_inspector
// Thread: Worker snapshots, UI selection, confirmation and final checks
// Ownership: Module scoped, no persistent data
// License: GPL-3.0
#include <winsock2.h>
#include <windows.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <tlhelp32.h>
#include "process.h"
#include "hud.h"
#include <windowsx.h>
#include "feedback.h"
#include <atomic>
#include <utility>
#include <map>
#include <set>
namespace coop::dev_inspector {
namespace {
ULONGLONG ticks(FILETIME t) { return (static_cast<ULONGLONG>(t.dwHighDateTime) << 32) | t.dwLowDateTime; }
std::wstring_view basename(std::wstring_view path) { return path.substr(path.find_last_of(L"\\/") + 1); }
bool sameLogin(HANDLE h) {
    TOKEN_STATISTICS info[2]{};
    HANDLE processesToCheck[]{GetCurrentProcess(), h};
    for (int i = 0; i < 2; i++) {
        HANDLE raw{};
        if (!OpenProcessToken(processesToCheck[i], TOKEN_QUERY, &raw))
            return false;
        Handle token(raw);
        DWORD bytes{};
        if (!GetTokenInformation(raw, TokenStatistics, &info[i], sizeof(TOKEN_STATISTICS), &bytes))
            return false;
    }
    return info[0].AuthenticationId.LowPart == info[1].AuthenticationId.LowPart &&
           info[0].AuthenticationId.HighPart == info[1].AuthenticationId.HighPart;
}
using Ports = std::map<DWORD, std::set<unsigned>>;
template <class Table, bool tcp> bool append(Ports &ports, ULONG family, DWORD filter) {
    DWORD bytes = 0;
    std::vector<BYTE> buffer;
    for (int retry = 0; retry < 4; ++retry) {
        DWORD error;
        if constexpr (tcp)
            error = GetExtendedTcpTable(buffer.data(), &bytes, FALSE, family, TCP_TABLE_OWNER_PID_ALL, 0);
        else
            error = GetExtendedUdpTable(buffer.data(), &bytes, FALSE, family, UDP_TABLE_OWNER_PID, 0);
        if (error == ERROR_NOT_SUPPORTED)
            return true;
        if (error == ERROR_INSUFFICIENT_BUFFER && bytes && bytes < 128 * 1024 * 1024) {
            buffer.resize(bytes);
            continue;
        }
        if (error != NO_ERROR || buffer.size() < sizeof(DWORD))
            return false;
        const auto *table = reinterpret_cast<const Table *>(buffer.data());
        for (DWORD i = 0; i < table->dwNumEntries; ++i) {
            const auto &row = table->table[i];
            if (!filter || filter == row.dwOwningPid)
                ports[row.dwOwningPid].insert(ntohs(static_cast<u_short>(row.dwLocalPort)));
        }
        return true;
    }
    return false;
}
Ports readPorts(DWORD filter = 0) {
    Ports p;
    if (!append<MIB_TCPTABLE_OWNER_PID, true>(p, AF_INET, filter) ||
        !append<MIB_TCP6TABLE_OWNER_PID, true>(p, AF_INET6, filter) ||
        !append<MIB_UDPTABLE_OWNER_PID, false>(p, AF_INET, filter) ||
        !append<MIB_UDP6TABLE_OWNER_PID, false>(p, AF_INET6, filter))
        throw std::runtime_error("owner table");
    return p;
}
} // namespace
std::vector<unsigned> ownedPorts(DWORD pid) {
    auto p = readPorts(pid);
    return {p[pid].begin(), p[pid].end()};
}
bool protectedName(DWORD pid, std::wstring_view path) {
    if (pid <= 4 || pid == GetCurrentProcessId() || path.empty())
        return true;
    auto name = basename(path);
    while (!name.empty() && (name.back() == L' ' || name.back() == L'.'))
        name.remove_suffix(1);
    if (name.size() >= 4 && CompareStringOrdinal(name.data() + name.size() - 4, 4, L".exe", 4, TRUE) == CSTR_EQUAL)
        name.remove_suffix(4);
    if (name.empty())
        return true;
    for (auto critical : {L"csrss", L"smss", L"wininit", L"winlogon", L"services", L"lsass", L"svchost", L"dwm",
                          L"explorer", L"system", L"registry", L"lsaiso", L"fontdrvhost", L"sihost", L"CoopTools",
                          L"lsm", L"memory compression", L"ntoskrnl", L"securityhealthservice", L"taskhostw",
                          L"msmpeng", L"startmenuexperiencehost", L"shellexperiencehost", L"logonui"})
        if (CompareStringOrdinal(name.data(), static_cast<int>(name.size()), critical, -1, TRUE) == CSTR_EQUAL)
            return true;
    return false;
}
namespace {
bool hasNoProtection(HANDLE h) noexcept {
    static const auto query = []() noexcept -> decltype(&::GetProcessInformation) {
        const HMODULE kernel = GetModuleHandleW(L"kernel32.dll");
        return kernel ? reinterpret_cast<decltype(&::GetProcessInformation)>(
                            GetProcAddress(kernel, "GetProcessInformation"))
                      : nullptr;
    }();
    PROCESS_PROTECTION_LEVEL_INFORMATION protection{};
    return query && query(h, ProcessProtectionLevelInfo, &protection, sizeof(protection)) &&
           protection.ProtectionLevel == PROTECTION_LEVEL_NONE;
}
} // namespace
std::optional<Identity> identify(HANDLE h) {
    if (!h || WaitForSingleObject(h, 0) != WAIT_TIMEOUT)
        return {};
    FILETIME born{}, exitTime{}, kernel{}, user{};
    Identity id{GetProcessId(h), 0, std::wstring(32768, 0)};
    DWORD len = static_cast<DWORD>(id.path.size());
    if (!id.pid || !GetProcessTimes(h, &born, &exitTime, &kernel, &user) || !ticks(born) ||
        !QueryFullProcessImageNameW(h, 0, id.path.data(), &len) || !len)
        return {};
    id.path.resize(len);
    id.path.shrink_to_fit();
    id.born = ticks(born);
    return id;
}
bool authorized(const Target &t) {
    const auto &id = t.identity;
    if (!id.born || protectedName(id.pid, id.path))
        return false;
    BOOL critical = TRUE;
    DWORD session{}, own{};
    const HANDLE h = t.handle.get();
    return identify(h) == id && IsProcessCritical(h, &critical) && !critical && hasNoProtection(h) &&
           ProcessIdToSessionId(id.pid, &session) && session != 0 &&
           ProcessIdToSessionId(GetCurrentProcessId(), &own) && session == own && sameLogin(h) &&
           WaitForSingleObject(h, 0) == WAIT_TIMEOUT;
}
namespace {
constexpr DWORD queryAccess = PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE;
} // namespace
ProcessSnapshot ProcessSnapshot::capture() {
    ProcessSnapshot snapshot;
    FILETIME now{};
    GetSystemTimePreciseAsFileTime(&now);
    snapshot.stamp = ticks(now);
    Handle snap(CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0));
    PROCESSENTRY32W e{};
    e.dwSize = sizeof(e);
    if (snap.get() == INVALID_HANDLE_VALUE || !Process32FirstW(snap.get(), &e))
        throw std::runtime_error("snapshot");
    do {
        snapshot.rows.emplace(e.th32ProcessID, Row{e.th32ParentProcessID, e.szExeFile, {}});
    } while (Process32NextW(snap.get(), &e));
    if (GetLastError() != ERROR_NO_MORE_FILES)
        throw std::runtime_error("snapshot incomplete");
    return snapshot;
}
bool ProcessSnapshot::collect(std::vector<Target> &targets, DWORD pid, ULONGLONG parentBorn, bool tree,
                              const Identity &root) const {
    auto it = rows.find(pid);
    if (it == rows.end() || protectedName(pid, it->second.name) || (parentBorn && pid == root.pid))
        return false;
    Handle query(OpenProcess(queryAccess, FALSE, pid));
    const auto actual = identify(query.get());
    if (!actual || actual->pid != pid || actual->born > stamp || actual->born == parentBorn ||
        (!parentBorn && *actual != root) ||
        _wcsicmp(it->second.name.c_str(), basename(actual->path).data()))
        return false;
    // Toolhelp retains the original parent's PID. An older process belongs to a previous
    // owner of that PID. Exclude its whole branch before requesting termination rights.
    if (actual->born < parentBorn)
        return true;
    if (targets.size() >= 32)
        return false;
    Target t{Handle(OpenProcess(queryAccess | PROCESS_TERMINATE, FALSE, pid)), *actual};
    if (!authorized(t))
        return false;
    targets.push_back(std::move(t));
    if (tree)
        for (const auto &[child, r] : rows)
            if (r.parent == pid && !collect(targets, child, actual->born, true, root))
                return false;
    return true;
}
std::vector<Target> ProcessSnapshot::select(const Identity &selected, bool tree) const {
    std::vector<Target> targets;
    if (!selected.born || protectedName(selected.pid, selected.path) ||
        !collect(targets, selected.pid, 0, tree, selected))
        return {};
    return targets;
}
std::vector<Target> prepareSelection(const Identity &selected, bool tree) {
    if (!selected.born || protectedName(selected.pid, selected.path))
        return {};
    return ProcessSnapshot::capture().select(selected, tree);
}
namespace {
enum class Mode { Force, Graceful, Escalate };
bool closeTargets(std::vector<Target> &targets, Mode mode) {
    if (targets.empty() || targets.size() > MAXIMUM_WAIT_OBJECTS || !std::ranges::all_of(targets, authorized))
        return false;
    if (mode != Mode::Force) {
        std::map<DWORD, HANDLE> owners;
        std::vector<HANDLE> waiting;
        for (const auto &target : targets) {
            owners.emplace(target.identity.pid, target.handle.get());
            waiting.push_back(target.handle.get());
        }
        const auto sendClose = [](HWND window, LPARAM arg) -> BOOL {
            if (!IsWindowVisible(window) || GetWindow(window, GW_OWNER))
                return TRUE;
            const auto &map = *reinterpret_cast<const std::map<DWORD, HANDLE> *>(arg);
            DWORD pid{};
            GetWindowThreadProcessId(window, &pid);
            const auto found = map.find(pid);
            if (found != map.end() && WaitForSingleObject(found->second, 0) == WAIT_TIMEOUT)
                PostMessageW(window, WM_CLOSE, 0, 0);
            return TRUE;
        };
        if (!EnumWindows(sendClose, reinterpret_cast<LPARAM>(&owners)))
            return false;
        const auto result = WaitForMultipleObjects(static_cast<DWORD>(waiting.size()), waiting.data(), TRUE, 400);
        if (result != WAIT_TIMEOUT || mode == Mode::Graceful)
            return result == WAIT_OBJECT_0;
    }
    for (auto it = targets.rbegin(); it != targets.rend(); ++it) {
        if (WaitForSingleObject(it->handle.get(), 0) == WAIT_OBJECT_0)
            continue;
        if (!authorized(*it) || !TerminateProcess(it->handle.get(), 1))
            return false;
    }
    return true;
}
struct Selector final : Module, Hud {
    bool confirmKill{true};
    static constexpr int actions[]{1,5,6,2,3};
    static constexpr int rowBase = 10;
    static constexpr int closeId = 7;
    static constexpr int page = 10;
    static constexpr int panelWidth = 780, inset = 18, gap = 8, groupGap = 24;
    static constexpr int buttonWidth = (panelWidth - 2*inset - 2*gap - 2*groupGap) / std::size(actions);
    static constexpr int buttonLeft(int i) {
        return inset + i*(buttonWidth+gap) + ((i>=1)+(i>=3))*(groupGap-gap);
    }
    int rowSlots{3};
    int actionsTop() const { return 48 + rowSlots*36 + 16; }
    int panelHeight() const { return actionsTop() + 36 + 20; }
    int first{}, current{-1}, hover{-1}, pressed{-1}, focus{};
    int horizontal{};
    std::wstring notice;
    struct Match {
        std::wstring label;
        std::optional<Identity> identity;
        std::set<unsigned> ports;
    };
    std::vector<Match> matches;
    std::string query;
    ComPtr<IDWriteTextFormat> titleFont, rowFont;
    std::wstring fontFamily;
    bool confirming{};
    static constexpr UINT completed = WM_APP + 489;
    UINT_PTR ticketNumber{};
    enum class JobKind { Scan, Prepare, Close };
    enum class RequestOutcome { Confirmed, Cancelled, Denied };
    struct Job {
        JobKind kind{JobKind::Scan};
        HWND receiver{};
        UINT_PTR ticket{};
        std::string query;
        std::wstring protectedLabel;
        std::optional<Identity> selected;
        bool tree{};
        Mode mode{Mode::Force};
        bool needsConfirmation{true};
        std::vector<Match> rows;
        std::vector<Target> targets;
        std::set<unsigned> ports;
        bool success{};
        std::atomic_bool cancelled{};
    };
    std::unique_ptr<Job> job;
    PTP_WORK work{};
    ~Selector() override { OnDismiss(); }
    void retire() noexcept {
        if (work) {
            job->cancelled = true;
            WaitForThreadpoolWorkCallbacks(work, TRUE);
            CloseThreadpoolWork(work);
            work = nullptr;
        }
        job.reset();
    }
    void OnDismiss() noexcept override {
        ++ticketNumber;
        retire();
        clear();
        titleFont.Reset();
        rowFont.Reset();
        fontFamily.clear();
        matches.clear();
    }
    static void scan(Job &task) {
        const auto &queryText = task.query;
        const bool byPort = queryText.starts_with(":port");
        const auto term = View(queryText).substr(std::min<size_t>(queryText.size(), 6));
        DWORD number = 0;
        const bool numeric = parse(term, number);
        const auto filter = wide(term);
        auto snap = ProcessSnapshot::capture();
        auto ports = byPort ? readPorts() : Ports{};
        for (auto &[pid, r] : snap.rows) {
            if (task.cancelled)
                return;
            std::wstring label;
            if (byPort) {
                if (!ports.contains(pid) || (numeric && !ports[pid].contains(number)))
                    continue;
                for (auto p : ports[pid])
                    label += std::format(L" :{}", p);
            } else if (!term.empty() && (numeric ? pid != number
                                                 : FindStringOrdinal(FIND_FROMSTART, r.name.c_str(), -1,
                                                                     filter.c_str(), -1, TRUE) < 0))
                continue;
            if (!protectedName(pid, r.name)) {
                Handle h(OpenProcess(queryAccess, FALSE, pid));
                r.shown = identify(h.get());
                if (r.shown &&
                    (r.shown->born > snap.stamp || _wcsicmp(r.name.c_str(), basename(r.shown->path).data())))
                    r.shown.reset();
            }
            auto text = std::format(L"  {}    PID {}    PPID {}   {}{}", r.name, pid, r.parent, label,
                                    r.shown ? L"" : task.protectedLabel);
            task.rows.push_back({std::move(text), std::move(r.shown), byPort ? std::move(ports[pid]) : std::set<unsigned>{}});
        }
    }
    static void CALLBACK execute(PTP_CALLBACK_INSTANCE, void *context, PTP_WORK) noexcept {
        auto &task = *static_cast<Job *>(context);
        try {
            if (task.kind == JobKind::Close) {
                task.success = closeTargets(task.targets, task.mode);
            } else if (task.kind == JobKind::Prepare) {
                task.targets = prepareSelection(*task.selected, task.tree);
                task.success = !task.targets.empty();
            } else {
                scan(task);
                task.success = true;
            }
        } catch (...) {
            task.success = false;
        }
        if (!task.cancelled)
            PostMessageW(task.receiver, completed, task.ticket, 0);
    }
    void refresh(int action = 1) {
        retire();
        auto task = std::make_unique<Job>();
        task->kind = action != 1 ? JobKind::Prepare : JobKind::Scan;
        task->receiver = hwnd;
        task->ticket = ++ticketNumber;
        task->query = query;
        if (action != 1) {
            const auto pos = static_cast<size_t>(current);
            if (pos >= matches.size() || !matches[pos].identity) {
                toast("toast.process.denied", ToastTone::Warning);
                return;
            }
            task->selected = matches[pos].identity;
            task->ports = matches[pos].ports;
            task->tree = action == 3 || action == 6;
            task->mode = action >= 5 ? Mode::Graceful : Mode::Force;
            task->needsConfirmation = confirmKill;
        } else {
            task->protectedLabel = local("process.protected", L"   [保护 / 只读]", L"   [protected / read-only]");
            matches.clear();
            first = horizontal = focus = 0;
            current = pressed = hover = -1;
            notice = local("process.loading", L"正在读取进程…", L"Loading processes…");
        }
        work = CreateThreadpoolWork(execute, task.get(), nullptr);
        if (!work) {
            failure();
            return;
        }
        job = std::move(task);
        InvalidateRect(hwnd,nullptr,FALSE);
        SubmitThreadpoolWork(work);
    }
    bool startClose(std::vector<Target> targets, Mode mode) {
        retire();
        auto task = std::make_unique<Job>();
        task->kind = JobKind::Close;
        task->receiver = hwnd;
        task->ticket = ++ticketNumber;
        task->query = query;
        task->mode = mode;
        task->targets = std::move(targets);
        work = CreateThreadpoolWork(execute, task.get(), nullptr);
        if (!work)
            return false;
        job = std::move(task);
        InvalidateRect(hwnd, nullptr, FALSE);
        SubmitThreadpoolWork(work);
        return true;
    }
    RequestOutcome request(Job &task, bool asyncClose) {
        auto &targets = task.targets;
        const auto &selected = *task.selected;
        ui_d2d::AcrylicConfirmRequest prompt;
        prompt.ownerHwnd = hwnd;
        prompt.cancelOnDeactivate = true;
        prompt.title = ui_d2d::ResolveHudText("confirm.process.title");
        prompt.confirmLabel = ui_d2d::ResolveHudText("confirm.process.action");
        prompt.message = ui_d2d::ResolveHudText("confirm.process.body");
        if (task.mode == Mode::Graceful)
            prompt.message = local("process.close", L"请求正常关闭，等待 400 ms。", L"Request close and wait 400 ms.");
        if (task.mode == Mode::Escalate)
            prompt.message = local("process.escalate", L"请求关闭，400 ms 后强制结束未退出的进程。",
                                   L"Request close, then force remaining processes to exit after 400 ms.");
        if (task.tree)
            prompt.message += local("process.tree", L"\n结束进程树", L"\nEnd process tree");
        for (const auto &t : targets)
            prompt.message += std::format(L"\nPID {}   {}", t.identity.pid, t.identity.path);
        DWORD port{};
        const bool filtered = task.query.starts_with(":port ") && task.query.size() > 6;
        if (filtered) {
            if (!parse(View(task.query).substr(6), port) || !task.ports.contains(port))
                return RequestOutcome::Denied;
            prompt.message += std::format(L"\n:{}", port);
        } else if (!task.ports.empty()) {
            prompt.message += L"\n";
            for (auto p : task.ports)
                prompt.message += std::format(L" :{}", p);
        }
        if (prompt.message.size() > 1800)
            return RequestOutcome::Denied;
        prompt.revalidateBeforeConfirm = [&] {
            return hwnd == task.receiver && ticketNumber == task.ticket &&
                   std::ranges::all_of(targets, authorized);
        };
        const auto answer = (task.needsConfirmation || confirmKill) ? ui_d2d::ShowAcrylicConfirm(prompt)
                                                                   : ui_d2d::AcrylicConfirmResult::Confirmed;
        if (answer == ui_d2d::AcrylicConfirmResult::Cancelled) {
            cancelled();
            return RequestOutcome::Cancelled;
        }
        if (answer != ui_d2d::AcrylicConfirmResult::Confirmed || !prompt.revalidateBeforeConfirm())
            return RequestOutcome::Denied;
        if (task.query.starts_with(":port")) {
            const auto ports = ownedPorts(selected.pid);
            if (!portsStillMatch(task.ports, ports, port))
                return RequestOutcome::Denied;
        }
        // Retain precisely the handles the user saw, including descendants. Never reopen a PID here.
        if (asyncClose && task.mode != Mode::Force)
            return startClose(std::move(targets), task.mode) ? RequestOutcome::Confirmed : RequestOutcome::Denied;
        if (!closeTargets(targets, task.mode))
            return RequestOutcome::Denied;
        toast("toast.process.closed");
        return RequestOutcome::Confirmed;
    }
    void finish() {
        WaitForThreadpoolWorkCallbacks(work, FALSE);
        CloseThreadpoolWork(work);
        work = nullptr;
        auto task = std::move(job);
        InvalidateRect(hwnd,nullptr,FALSE);
        if (task->kind == JobKind::Close) {
            if (task->success)
                toast("toast.process.closed");
            else
                toast("toast.process.denied", ToastTone::Error);
            if (hwnd)
                refresh();
            return;
        }
        if (task->kind == JobKind::Prepare) {
            confirming = true;
            struct Reset {
                bool &flag;
                ~Reset() { flag = false; }
            } reset{confirming};
            try {
                const auto outcome = task->success ? request(*task, true) : RequestOutcome::Denied;
                if (outcome == RequestOutcome::Denied)
                    toast("toast.process.denied", ToastTone::Error);
            } catch (...) {
                failure();
            }
            if (hwnd && !job)
                refresh();
            return;
        }
        notice.clear();
        if (!task->success) {
            notice = ui_d2d::ResolveHudText("common.failed");
            failure();
            return;
        }
        matches = std::move(task->rows);
        const auto slots = std::clamp(static_cast<int>(matches.size()),3,page);
        RECT frame{};
        MONITORINFO monitor{};
        monitor.cbSize = sizeof(monitor);
        if (slots != rowSlots && GetWindowRect(hwnd,&frame) &&
            GetMonitorInfoW(MonitorFromWindow(hwnd,MONITOR_DEFAULTTONEAREST),&monitor)) {
            const auto& workArea = monitor.rcWork;
            const int old = rowSlots;
            rowSlots = slots;
            const int height = MulDiv(panelHeight(),static_cast<int>(GetDpiForWindow(hwnd)),96);
            const int top = std::clamp<int>((frame.top+frame.bottom-height)/2,workArea.top,
                                           std::max<int>(workArea.top,workArea.bottom-height));
            if (!SetWindowPos(hwnd,nullptr,frame.left,top,frame.right-frame.left,height,
                              SWP_NOACTIVATE | SWP_NOZORDER)) rowSlots = old;
        }
        if (matches.empty())
            notice = local("process.empty", L"无匹配进程", L"No matching processes");
    }
    bool available(int action) const {
        if (action == closeId) return true;
        if (job || confirming) return false;
        if (action == 1 || action >= rowBase) return true;
        return current >= 0 && current < static_cast<int>(matches.size()) && matches[current].identity.has_value();
    }
    int hit(POINT point) const {
        const int dpi = static_cast<int>(GetDpiForWindow(hwnd));
        int x = MulDiv(point.x,96,dpi), y = MulDiv(point.y,96,dpi);
        if (x >= 734 && x < 780 && y >= 0 && y < 44) return closeId;
        if (x >= 18 && x < 762 && y >= 48 && y < 48+36*rowSlots) {
            int row = first + (y-48)/36;
            if (row < static_cast<int>(matches.size())) return rowBase + row;
        }
        if (y >= actionsTop() && y < actionsTop()+36) {
            for (int i=0;i<5;++i)
                if (x >= buttonLeft(i) && x < buttonLeft(i)+buttonWidth) return actions[i];
        }
        return -1;
    }
    void selectRow(int row) {
        if (matches.empty()) return;
        current = std::clamp(row,0,static_cast<int>(matches.size())-1);
        first = std::clamp(first,std::max(0,current+1-rowSlots),current);
        focus = 0;
        InvalidateRect(hwnd,nullptr,FALSE);
    }
    void activate(int action) {
        if (action < 1 || !available(action)) return;
        if (action == closeId) close();
        else if (action >= rowBase) selectRow(action-rowBase);
        else refresh(action);
    }
    bool ensureFonts() {
        const std::wstring_view family(theme->typography.uiFontFamily);
        if (titleFont && rowFont && fontFamily == family)
            return true;
        ComPtr<IDWriteTextFormat> heading, body;
        auto make = [&](float size, DWRITE_FONT_WEIGHT weight, ComPtr<IDWriteTextFormat> &out) {
            if (FAILED(ui_d2d::CreateHudTextFormat(write.Get(), L"端口与进程 Ports",
                                                   theme->typography.uiFontFamily, size, weight, false, &out)))
                return false;
            out->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
            out->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
            return true;
        };
        if (!make(15.f, DWRITE_FONT_WEIGHT_SEMI_BOLD, heading) || !make(13.f, DWRITE_FONT_WEIGHT_NORMAL, body))
            return false;
        titleFont = std::move(heading);
        rowFont = std::move(body);
        fontFamily.assign(family.begin(), family.end());
        return true;
    }
    void draw(ID2D1RenderTarget *rt) override {
        using namespace ui_d2d;
        const auto& mat = GetAcrylicMaterial(*theme);
        const auto& colors = theme->colors;
        ComPtr<ID2D1SolidColorBrush> brush;
        if (FAILED(rt->CreateSolidColorBrush(colors.text,&brush)) || !ensureFonts()) return;
        auto text = [&](std::wstring_view line, D2D1_RECT_F box, bool heading = false) {
            auto *fmt = heading ? titleFont.Get() : rowFont.Get();
            brush->SetColor(colors.text);
            rt->DrawText(line.data(),static_cast<UINT32>(line.size()),fmt,box,brush.Get(),D2D1_DRAW_TEXT_OPTIONS_CLIP);
        };
        text(local("process.title",L"端口与进程",L"Ports and processes"), {20,0,728,44},true);
        if (!notice.empty()) text(notice,{24,48,760,88});
        const int count = static_cast<int>(matches.size());
        for (int i=first;i<std::min(first+rowSlots,count);++i) {
            const float y = 48.f+(i-first)*36.f;
            auto rect = D2D1::RoundedRect({18,y,762,y+36},mat.controlRadiusDip,mat.controlRadiusDip);
            if (i==current || i+rowBase==hover) {
                brush->SetColor(i+rowBase==pressed ? colors.press : i==current ? colors.tile : colors.hover);
                rt->FillRoundedRectangle(rect,brush.Get());
                if (focus==0 && i==current) {
                    brush->SetColor(colors.text2);
                    rt->DrawRoundedRectangle(rect,brush.Get());
                }
            } else if (i!=first) {
                brush->SetColor(colors.line);
                rt->DrawLine({24,y},{756,y},brush.Get());
            }
            rt->PushAxisAlignedClip({24,y,756,y+36}, D2D1_ANTIALIAS_MODE_ALIASED);
            text(matches[i].label,{24.f-horizontal,y,756,y+36});
            rt->PopAxisAlignedClip();
        }
        if (count>rowSlots) {
            float step = 36.f*rowSlots/count;
            brush->SetColor(colors.text3);
            rt->FillRoundedRectangle(D2D1::RoundedRect({768,48+step*first,771,48+step*(first+rowSlots)},1.5f,1.5f),brush.Get());
        }
        auto button = [&](int action,std::wstring_view label,D2D1_RECT_F rect,int index) {
            GhostButtonSpec spec{};
            spec.label = label;
            spec.focused = index==focus;
            auto material = mat;
            if (action==closeId && hover==action) {
                material.text = colors.priText;
                material.hoverFill = material.pressFill = D2D1::ColorF(0xc42b1c);
            } else if (action!=closeId) {
                brush->SetColor(colors.surface);
                rt->FillRoundedRectangle(D2D1::RoundedRect(rect,mat.controlRadiusDip,mat.controlRadiusDip),brush.Get());
            }
            using State = GhostButtonState;
            auto state = !available(action) ? State::Disabled : hover!=action ? State::Normal :
                pressed==action ? State::Pressed : State::Hovered;
            (void)DrawGhostIconButton(rt,write.Get(),nullptr,rect,spec,material,*theme,state);
        };
        button(closeId,L"×",{734,0,780,44},6);
        const std::wstring labels[]{
            local("process.refresh",L"刷新",L"Refresh"),local("process.graceful",L"正常关闭",L"Close"),
            local("process.grace_tree",L"关闭进程树",L"Close tree"),local("process.end",L"结束所选…",L"End selected…"),
            local("process.end_tree",L"结束进程树…",L"End tree…")};
        for (int i=0;i<5;++i) {
            const float x = static_cast<float>(buttonLeft(i));
            const float y = static_cast<float>(actionsTop());
            if (i==1 || i==3) {
                brush->SetColor(colors.line);
                rt->DrawLine({x-12,y+6},{x-12,y+30},brush.Get());
            }
            button(actions[i],labels[i],{x,y,x+buttonWidth,y+36},i+1);
        }
    }
    LRESULT message(UINT msg, WPARAM w, LPARAM l) override {
        if (msg == WM_DESTROY) {
            retire();
            titleFont.Reset();
            rowFont.Reset();
            write.Reset();
            fontFamily.clear();
            matches.clear();
        }
        if (msg == completed && job && job->ticket == w) {
            finish();
            return 0;
        }
        // Expose the one unambiguous loaded result to screen readers without
        // changing selection or providing an automation path for actions.
        if ((msg==WM_GETTEXT || msg==WM_GETTEXTLENGTH) && !job && matches.size()==1) {
            const auto& line = matches.front().label;
            if (msg==WM_GETTEXTLENGTH) return static_cast<LRESULT>(line.size());
            if (!w || !l) return 0;
            auto* dst = reinterpret_cast<wchar_t*>(l);
            const auto count = std::min<size_t>(w-1,line.size());
            std::copy_n(line.data(),count,dst);
            dst[count] = 0;
            return static_cast<LRESULT>(count);
        }
        if (msg == WM_NCHITTEST) {
            POINT p{GET_X_LPARAM(l),GET_Y_LPARAM(l)};
            ScreenToClient(hwnd,&p);
            if (hit(p)!=closeId && p.y < MulDiv(44,static_cast<int>(GetDpiForWindow(hwnd)),96)) return HTCAPTION;
            return HTCLIENT;
        }
        if (msg == WM_DPICHANGED) {
            const auto& r = *reinterpret_cast<const RECT*>(l);
            SetWindowPos(hwnd,nullptr,r.left,r.top,r.right-r.left,r.bottom-r.top,SWP_NOZORDER|SWP_NOACTIVATE);
        }
        if (msg == WM_MOUSEMOVE || msg == WM_LBUTTONDOWN || msg == WM_LBUTTONUP) {
            const int id = hit({GET_X_LPARAM(l),GET_Y_LPARAM(l)});
            TRACKMOUSEEVENT track{sizeof(track),TME_LEAVE,hwnd,0};
            TrackMouseEvent(&track);
            if (msg == WM_MOUSEMOVE && hover == id) return 0;
            hover = id;
            InvalidateRect(hwnd,nullptr,FALSE);
            if (msg == WM_LBUTTONDOWN && id>=0 && available(id)) {
                pressed=id;
                SetCapture(hwnd);
            } else if (msg == WM_LBUTTONUP && GetCapture()==hwnd) {
                const int start = std::exchange(pressed,-1);
                ReleaseCapture();
                if (start==id) activate(id);
            }
            return 0;
        }
        if (msg == WM_CAPTURECHANGED || msg == WM_MOUSELEAVE) {
            if (msg == WM_CAPTURECHANGED) pressed=-1; else hover=-1;
            InvalidateRect(hwnd,nullptr,FALSE);
            return 0;
        }
        if (msg == WM_MOUSEWHEEL || msg == WM_MOUSEHWHEEL || msg == WM_KEYDOWN) {
            if (msg==WM_MOUSEHWHEEL || (msg==WM_MOUSEWHEEL && (w & MK_SHIFT))) {
                const int direction = msg==WM_MOUSEHWHEEL ? 1 : -1;
                horizontal = std::clamp(horizontal+direction*(GET_WHEEL_DELTA_WPARAM(w)>0 ? 80 : -80),0,2200);
            } else if (msg==WM_MOUSEWHEEL) {
                first = std::clamp(first+(GET_WHEEL_DELTA_WPARAM(w)>0 ? -3 : 3),0,std::max(0,static_cast<int>(matches.size())-rowSlots));
            } else if (w==VK_ESCAPE) { close(); return 0; }
            else if (w==VK_UP || w==VK_DOWN) selectRow(current+(w==VK_UP ? -1 : 1));
            else if (w==VK_PRIOR || w==VK_NEXT) selectRow(current+(w==VK_PRIOR ? -rowSlots : rowSlots));
            else if (w==VK_LEFT || w==VK_RIGHT) horizontal=std::clamp(horizontal+(w==VK_LEFT ? -80 : 80),0,2200);
            else if (w==VK_TAB) {
                do { focus=(focus+(GetKeyState(VK_SHIFT)<0 ? 6 : 1))%7; }
                while (focus>0 && focus<6 && !available(actions[focus-1]));
            } else if (w==VK_F5) activate(1);
            else if ((w==VK_RETURN || w==VK_SPACE) && focus && !(l & (1LL<<30))) {
                activate(focus==6 ? closeId : actions[focus-1]);
                return 0;
            }
            InvalidateRect(hwnd,nullptr,FALSE);
            return 0;
        }
        return Hud::message(msg,w,l);
    }
    Status direct(View arg, Mode mode) {
        if (mode == Mode::Graceful && arg.ends_with(" --force")) {
            arg.remove_suffix(8);
            mode = Mode::Escalate;
        }
        const bool byPid = arg.starts_with("pid ") || arg.starts_with("pid:");
        const bool byPort = arg.starts_with("port ") || arg.starts_with("port:") || arg.starts_with(":");
        if (byPid || byPort)
            arg.remove_prefix(byPid ? 4 : arg.front() == ':' ? 1 : 5);
        DWORD value{};
        if (!parse(arg, value) || !value || (byPort ? value > 65535 : value <= 4))
            return invalid;
        auto snap = ProcessSnapshot::capture();
        DWORD pid = byPort ? 0 : value;
        Job task;
        if (!byPid && value <= 65535) {
            for (const auto &[owner, ports] : readPorts()) {
                if (!ports.contains(value))
                    continue;
                // Never guess between a live PID and another process's port, or shared ports.
                if (!owner || !task.ports.empty() || (!byPort && snap.rows.contains(value) && owner != value))
                    return invalid;
                pid = owner;
                task.ports = ports;
                task.query = std::format(":port {}", value);
            }
        }
        if (!pid || !snap.rows.contains(pid))
            return invalid;
        Handle handle(OpenProcess(queryAccess, FALSE, pid));
        task.selected = identify(handle.get());
        if (!task.selected)
            return fail;
        task.tree = true;
        task.mode = mode;
        task.needsConfirmation = confirmKill;
        task.targets = snap.select(*task.selected, true);
        if (task.targets.empty())
            return fail;
        task.receiver = hwnd;
        task.ticket = ticketNumber;
        confirming = true;
        struct Reset {
            bool &flag;
            ~Reset() { flag = false; }
        } reset{confirming};
        const auto outcome = request(task, false);
        return outcome == RequestOutcome::Confirmed ? ok
             : outcome == RequestOutcome::Cancelled ? Status::Busy
                                                    : fail;
    }
    Status run(View s) override {
        if (s.starts_with("theme "))
            return update(s);
        if (confirming)
            return Status::Busy;
        if (s == "settings port_confirm_kill true" || s == "settings port_confirm_kill false") {
            confirmKill = s.ends_with("true");
            return ok;
        }
        if (s.starts_with("kill ") || s.starts_with("kill_graceful ")) {
            if (job)
                return Status::Busy;
            return s.starts_with("kill ") ? direct(s.substr(5), Mode::Force)
                                          : direct(s.substr(14), Mode::Graceful);
        }
        if (s.empty())
            s = ":port";
        if (s.size() > 256 ||
            !(s == ":port" || s == ":kill" || s.starts_with(":port ") || s.starts_with(":kill ")))
            return invalid;
        DWORD port{};
        if (s.starts_with(":port ") && s.size() > 6 && (!parse(s.substr(6), port) || !port || port > 65535))
            return invalid;
        query = s;
        if (!create(WS_EX_APPWINDOW, WS_POPUP | WS_SYSMENU, local("process.title", L"Co-op Tools · 端口与进程", L"Co-op Tools · Ports and processes").c_str()))
            return fail;
        try {
            POINT anchor{};
            if (!GetCursorPos(&anchor)) {
                RECT fg{};
                if (HWND active = GetForegroundWindow(); active && GetWindowRect(active, &fg))
                    anchor = {(fg.left + fg.right) / 2, (fg.top + fg.bottom) / 2};
            }
            MONITORINFO mi{};
            mi.cbSize = sizeof(mi);
            RECT r{};
            if (GetMonitorInfoW(MonitorFromPoint(anchor, MONITOR_DEFAULTTONEAREST), &mi))
                r = mi.rcWork;
            else
                SystemParametersInfoW(SPI_GETWORKAREA, 0, &r, 0);
            SetWindowPos(hwnd, nullptr, r.left, r.top, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
            const int dpi = static_cast<int>(GetDpiForWindow(hwnd));
            auto px = [dpi](int v) { return MulDiv(v, dpi, 96); };
            refresh();
            const int w = px(panelWidth), h = px(panelHeight());
            const int x = std::clamp<int>(r.left + (r.right - r.left - w) / 2, r.left, std::max<int>(r.left, r.right - w));
            const int y = std::clamp<int>(r.top + (r.bottom - r.top - h) / 2, r.top, std::max<int>(r.top, r.bottom - h));
            SetWindowPos(hwnd, HWND_TOP, x, y, w, h, SWP_SHOWWINDOW);
            SetForegroundWindow(hwnd);
            return ok;
        } catch (...) {
            close();
            throw;
        }
    }
};
} // namespace
std::unique_ptr<IToolModule> processes() { return std::make_unique<Selector>(); }
} // namespace coop::dev_inspector
