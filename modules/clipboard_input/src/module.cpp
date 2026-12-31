// Purpose: CommandBus adapters, private reply pipes and clipboard listener
// Entry: Register
// Layer: L4
// Thread: host UI pump, cancellable worker per in-flight reply
// Ownership: shared domain dies after both tools are unregistered
// License: GPL-3.0
#include "../register.h"
#include <coop/PhysicalInput.h>
#include "native.h"
#include "thumb_wic.h"
#include "editor.h"
#include <coop/platform_win.h>
#include <coop/ui_d2d/Acrylic.h>
#include <charconv>
#include <chrono>
#include <list>
#include <functional>
#include <condition_variable>
#include <mutex>

namespace coop::clipboard_input {
namespace {
using foundation::UniqueHandle;
using Produce = std::function<std::string(HANDLE)>;

struct Reply {
    ToolId owner;
    UniqueHandle pipe, cancel{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
    std::atomic<bool> done{};
    std::thread thread;
    Reply(ToolId tool, UniqueHandle server, HWND notify, UINT doneMessage, Produce produce)
        : owner(tool), pipe(std::move(server)) {
        check(!!cancel);
        thread = std::thread([this, notify, doneMessage, produce = std::move(produce)] {
            try {
                auto bytes = produce(cancel.get());
                if (bytes.size() <= maxPayload && WaitForSingleObject(cancel.get(), 0) == WAIT_TIMEOUT)
                    run(bytes);
            } catch (...) {
                if (WaitForSingleObject(cancel.get(), 0) == WAIT_TIMEOUT) {
                    try { run(R"({"ok":false,"error":"read_failed"})"); }
                    catch (...) { /* Ignore fallback error-frame allocation failure during unwind. */ }
                }
            }
            pipe.reset();
            done.store(true, std::memory_order_release);
            if (notify) PostMessageW(notify, doneMessage, 0, 0);
        });
    }
    ~Reply() {
        SetEvent(cancel.get());
        if (thread.joinable()) thread.join();
    }
    void run(const std::string& bytes) noexcept {
        UniqueHandle signal(CreateEventW(nullptr, TRUE, FALSE, nullptr));
        if (!signal) return;
        OVERLAPPED ov{};
        ov.hEvent = signal.get();
        const ULONGLONG deadline = GetTickCount64() + 5000;
        auto wait = [&](BOOL ok, DWORD expected, bool connecting = false) {
            if (!ok) {
                const auto error = GetLastError();
                if (connecting && error == ERROR_PIPE_CONNECTED) return true;
                if (error != ERROR_IO_PENDING) return false;
                HANDLE events[]{signal.get(), cancel.get()};
                const auto now = GetTickCount64();
                if (WaitForMultipleObjects(2, events, FALSE, now < deadline ? static_cast<DWORD>(deadline-now) : 0)
                    != WAIT_OBJECT_0) {
                    CancelIoEx(pipe.get(), &ov);
                    DWORD ignored{};
                    GetOverlappedResult(pipe.get(), &ov, &ignored, TRUE);
                    return false;
                }
            }
            DWORD n{};
            return GetOverlappedResult(pipe.get(), &ov, &n, FALSE) && (connecting || expected == n);
        };
        if (!wait(ConnectNamedPipe(pipe.get(), &ov), 0, true)) return;
        const DWORD len = static_cast<DWORD>(bytes.size());
        ov = {}; ov.hEvent = signal.get();
        if (!wait(WriteFile(pipe.get(), &len, sizeof(len), nullptr, &ov), sizeof(len))) return;
        ov = {}; ov.hEvent = signal.get();
        if (!wait(WriteFile(pipe.get(), bytes.data(), len, nullptr, &ov), len)) return;
        // Keep unread bytes alive until the reader closes. Never block on FlushFileBuffers.
        BYTE ignored{};
        ov = {}; ov.hEvent = signal.get();
        wait(ReadFile(pipe.get(), &ignored, 1, nullptr, &ov), 1);
    }
};
// One FIFO and a private WAL connection. Never hand clipboard handles or block the UI thread.
class HistoryWriter {
    static constexpr size_t maxPendingItems = 16;
    static constexpr size_t maxPendingBytes = 32u << 20;
    std::mutex mutex;
    std::condition_variable changed;
    std::deque<Clip> pending;
    size_t pendingBytes{};
    size_t outstanding{};
    size_t dropped{};
    size_t writtenSinceReclaim{};
    bool closing{};
    bool trimPending{};
    std::thread worker;
    static size_t clipSize(const Clip& item) noexcept {
        return item.bytes.size() + item.html.size() + item.rtf.size() + item.preview.size();
    }
    static void releasePayload(Clip& item) noexcept {
        std::string{}.swap(item.bytes);
        std::string{}.swap(item.html);
        std::string{}.swap(item.rtf);
        std::string{}.swap(item.preview);
    }
    void run(const std::filesystem::path& file) noexcept {
        WorkerApartment apartment;
        std::optional<Store> writer;
        std::unique_lock guard(mutex);
        for (;;) {
            changed.wait(guard, [&]{ return closing || trimPending || !pending.empty(); });
            if (pending.empty()) {
                if (closing) return;
                if (trimPending) {
                    trimPending = false;
                    guard.unlock();
                    if (writer) writer->reclaim(64, true);
                    guard.lock();
                }
                continue;
            }
            Clip item = std::move(pending.front());
            pendingBytes -= clipSize(item);
            pending.pop_front();
            // Drain original clips on shutdown. Missing thumbnails can be built on demand.
            const bool canDecode = !closing && SUCCEEDED(apartment.result);
            guard.unlock();
            try {
                if (!writer) writer.emplace(file);
                writer->record(item, canDecode);
            } catch (...) { OutputDebugStringW(L"CoopTools: history write failed\n"); }
            // Release payload capacity immediately, even when the database write failed.
            releasePayload(item);
            guard.lock();
            --outstanding;
            const bool shouldReclaim = writer && !closing && ++writtenSinceReclaim >= 64 && pending.empty();
            if (shouldReclaim) writtenSinceReclaim = 0;
            changed.notify_all();
            if (shouldReclaim) {
                guard.unlock();
                writer->reclaim(32, false);
                guard.lock();
            }
        }
    }
public:
    ~HistoryWriter() {
        if (!worker.joinable()) return;
        { std::lock_guard guard(mutex); closing = true; }
        changed.notify_all();
        worker.join();
    }
    void enqueue(Clip item, const std::filesystem::path& file) {
        const size_t bytes = clipSize(item);
        std::lock_guard guard(mutex);
        if (!worker.joinable()) worker = std::thread(&HistoryWriter::run, this, file);
        while (!pending.empty() &&
               (pending.size() >= maxPendingItems || pendingBytes + bytes > maxPendingBytes)) {
            auto& oldest = pending.front();
            pendingBytes -= clipSize(oldest);
            releasePayload(oldest);
            pending.pop_front();
            --outstanding;
            ++dropped;
        }
        pending.push_back(std::move(item));
        pendingBytes += bytes;
        ++outstanding;
        changed.notify_one();
    }
    void requestTrim() noexcept {
        std::lock_guard guard(mutex);
        if (!worker.joinable() || closing) return;
        trimPending = true;
        changed.notify_one();
    }
    bool drainFor(DWORD timeoutMs) noexcept {
        std::unique_lock guard(mutex);
        if (!outstanding) return true;
        return changed.wait_for(guard, std::chrono::milliseconds(timeoutMs),
                                [&]{ return !outstanding; });
    }
    bool waitDrained(HANDLE cancel, DWORD timeoutMs) noexcept {
        const auto deadline = GetTickCount64() + timeoutMs;
        std::unique_lock guard(mutex);
        while (outstanding) {
            if (cancel && WaitForSingleObject(cancel, 0) != WAIT_TIMEOUT) return false;
            const auto now = GetTickCount64();
            if (now >= deadline) return false;
            const auto step = std::min<ULONGLONG>(25, deadline - now);
            changed.wait_for(guard, std::chrono::milliseconds(step), [&]{ return !outstanding; });
        }
        return true;
    }
};
class Domain {
    std::filesystem::path dbFile;
    std::optional<Store> store;
    HistoryWriter history;
    std::list<Reply> replies;
    Expander expander;
    Queue queue;
    const std::filesystem::path& databasePath() {
        if (dbFile.empty()) dbFile = dataPath();
        return dbFile;
    }
    inline static thread_local Domain* queueOwner{};
    HHOOK queueHook{};
    static constexpr UINT queueMessage = WM_APP + 23;
    static constexpr UINT queueReleased = WM_APP + 26;
    static constexpr UINT queueReady = WM_APP + 27;
    static constexpr UINT queueExpired = WM_APP + 28;
    static constexpr UINT queueExit = WM_APP + 29;
    WPARAM queueGeneration{};
    PasteWake queueWake;
    PasteChord chord;
    Target queuedTarget{};
    ULONGLONG queueDeadline{};
    bool pendingPaste{};
    static LRESULT CALLBACK onQueue(int code, WPARAM msg, LPARAM data) noexcept {
        auto self = queueOwner;
        if (code == HC_ACTION && self) {
            const auto& k = *reinterpret_cast<const KBDLLHOOKSTRUCT*>(data);
            if (physical_input::keyboard(physical_input::Consumer::Queue,k)) {
                if (self->pendingPaste && self->chord.update(k.vkCode, !(k.flags & LLKHF_UP)))
                    PostMessageW(self->window, queueReleased, self->queueGeneration, 0);
                if (msg == WM_KEYDOWN && k.vkCode == VK_ESCAPE) {
                    if (PostMessageW(self->window, queueExit, self->queueGeneration, 0)) {
                        self->pendingPaste = false;
                        return 1;
                    }
                } else if (msg == WM_KEYDOWN && k.vkCode == 'V' && (GetAsyncKeyState(VK_CONTROL) & 0x8000) &&
                    !((GetAsyncKeyState(VK_MENU) | GetAsyncKeyState(VK_SHIFT) |
                       GetAsyncKeyState(VK_LWIN) | GetAsyncKeyState(VK_RWIN)) & 0x8000)) {
                    if (self->pendingPaste) return 1;
                    GUITHREADINFO gui{sizeof(gui)};
                    if (GetGUIThreadInfo(0, &gui) &&
                        PostMessageW(self->window, queueMessage, self->queueGeneration,
                                     reinterpret_cast<LPARAM>(gui.hwndFocus))) {
                        self->chord = {(GetAsyncKeyState(VK_LCONTROL) & 0x8000) != 0,
                                       (GetAsyncKeyState(VK_RCONTROL) & 0x8000) != 0, true};
                        self->queueDeadline = GetTickCount64() + 1500;
                        self->pendingPaste = true;
                        return 1;
                    }
                }
            }
        }
        return CallNextHookEx(nullptr, code, msg, data);
    }
    void disarmHooks() noexcept {
        if (queueHook) UnhookWindowsHookEx(std::exchange(queueHook, nullptr));
        if (queueOwner == this) queueOwner = nullptr;
        ++queueGeneration;
        pendingPaste = false;
        queuedTarget = {};
    }
    void disarm() noexcept {
        disarmHooks();
        queueWake.cancel();
    }
    void resetQueue() noexcept {
        disarm();
        queue.ids.clear();
        queue.consumed.clear();
        queue.loop = false;
    }
    void syncQueue(bool toast = true) {
        if (queue.ids.empty()) disarm();
        else if (!queueHook) {
            check(!queueOwner);
            sink();
            queueHook = SetWindowsHookExW(WH_KEYBOARD_LL, onQueue, GetModuleHandleW(nullptr), 0);
            check(queueHook != nullptr);
            queueOwner = this;
        }
        if (toast && queue.total())
            ui_d2d::ShowGlobalToast(L"顺序粘贴 " + std::to_wstring(queue.consumed.size()) + L"/" +
                std::to_wstring(queue.total()) + (queue.loop ? L" · 循环" : L"") +
                (queue.ids.empty() ? L" · 完成" : L" · Ctrl+V 继续 · Esc 退出"));
    }
    Status advance(const Target& target) {
        const auto result = queue.next([&](Id id) {
            auto item = store->get(id);
            return hideDrawer() ? deliver(sink(), target, item, "queue") : Status::Busy;
        });
        syncQueue();
        return result;
    }
    void queueEvent(UINT message, WPARAM token, LPARAM focus) {
        if (!queueHook) return;
        if (message == queueExit) {
            if (token != queueGeneration) return;
            resetQueue();
            ui_d2d::ShowGlobalToast(L"已退出顺序粘贴");
            return;
        }
        if (message == queueMessage) {
            if (!pendingPaste || token != queueGeneration) return;
            queuedTarget = platform_win::CaptureFocusSnapshot();
            const auto now = GetTickCount64();
            if (!queuedTarget || queuedTarget.focus != reinterpret_cast<HWND>(focus) ||
                now >= queueDeadline ||
                !queueWake.arm(window, queueExpired, static_cast<DWORD>(queueDeadline-now))) pendingPaste = false;
            return;
        }
        if (!pendingPaste) return;
        if (message == queueReleased) {
            if (token != queueGeneration) return;
            // Low-level hooks run before the foreground queue observes key-up.
            if (!queueWake.arm(window, queueReady, 10)) pendingPaste = false;
            return;
        }
        if (!queueWake.consume(token)) return;
        pendingPaste = false;
        if (message == queueExpired || GetTickCount64() > queueDeadline || chord.v || chord.left || chord.right)
            return;
        const bool held = ((GetAsyncKeyState(VK_CONTROL) | GetAsyncKeyState('V')) & 0x8000) != 0;
        if (!held && focused(queuedTarget)) advance(queuedTarget);
    }
    Target previous;
    HWND window{};
    bool monitoring{}, expanding{}, suspended{}, listening{}, handling{}, ole{};
    DWORD sequence{}, retrySequence{}, ignoredSequence{};
    bool capturing{}, captureAgain{};
    bool fault{};
    static constexpr UINT retryMessage = WM_APP + 22;
    static constexpr UINT replyDoneMessage = WM_APP + 30;
    PTP_TIMER timer{};
    RetryBudget retries;
    static void CALLBACK retryReady(PTP_CALLBACK_INSTANCE, void* ctx, PTP_TIMER) noexcept {
        auto& self = *static_cast<Domain*>(ctx);
        PostMessageW(self.window, retryMessage, self.retries.ticket.load(), 0);
    }
    void cancelRetry() noexcept {
        if (timer) {
            SetThreadpoolTimer(timer, nullptr, 0, 0);
            WaitForThreadpoolTimerCallbacks(timer, TRUE);
        }
        retries.reset();
    }
    bool scheduleRetry() noexcept {
        const auto delay = retries.nextDelay();
        if (!delay) return false;
        if (!timer) timer = CreateThreadpoolTimer(retryReady, this, nullptr);
        if (!timer) return false;
        LARGE_INTEGER relative{};
        relative.QuadPart = -10000LL * delay;
        FILETIME due{relative.LowPart, static_cast<DWORD>(relative.HighPart)};
        SetThreadpoolTimer(timer, &due, 0, 0);
        return true;
    }
    void clipboardChanged(UINT message, WPARAM ticket) {
        if (message == retryMessage && !retries.consume(ticket)) return;
        // Delayed rendering may pump messages in GetClipboardData. Coalesce
        // nested notifications instead of borrowing handles or the store twice.
        if (capturing) {
            captureAgain = true;
            return;
        }
        const auto current = GetClipboardSequenceNumber();
        if (message == WM_CLIPBOARDUPDATE) {
            if (current && retries.pending && current == retrySequence) return;
            cancelRetry();
        }
        if (current && current == sequence) return;
        if ((current && current == ignoredSequence) || GetClipboardOwner() == window) {
            sequence = current;
            return;
        }
        // Defer own-process clipboard publications (e.g. ColorPicker copy) by one retry slot
        // so immediate post-copy readers never collide with the resident monitor lock.
        if (message == WM_CLIPBOARDUPDATE) {
            DWORD ownerPid{};
            if (HWND owner = GetClipboardOwner(); owner && GetWindowThreadProcessId(owner, &ownerPid) &&
                ownerPid == GetCurrentProcessId()) {
                retrySequence = current;
                if (scheduleRetry()) return;
            }
        }
        capturing = true;
        struct Finish {
            Domain& domain;
            ~Finish() {
                domain.capturing = false;
                if (std::exchange(domain.captureAgain, false) && domain.listening)
                    PostMessageW(domain.window, WM_CLIPBOARDUPDATE, 0, 0);
            }
        } finish{*this};
        auto result = capture(window, false, CaptureIntent::Monitor);
        if (!listening || suspended) return;
        if (result.busy) {
            retrySequence = current;
            // Contention belongs to this notification, never to the next
            // unrelated user command (e.g. showing the clipboard drawer).
            if (!scheduleRetry()) OutputDebugStringW(L"CoopTools: skipped busy clipboard\n");
            return;
        }
        sequence = current;
        if (result.clip) history.enqueue(std::move(*result.clip), databasePath());
    }
    void reapReplies() noexcept {
        replies.remove_if([](const Reply& r) { return r.done.load(std::memory_order_acquire); });
    }
    void cancelReplies(std::optional<ToolId> owner = {}) noexcept {
        // Wake all pending I/O and decode waiters before joining the first worker.
        for (auto& r : replies) if (!owner || r.owner == *owner) SetEvent(r.cancel.get());
        replies.remove_if([owner](const Reply& r) {
            return !owner || r.owner == *owner || r.done.load(std::memory_order_acquire);
        });
    }
    static LRESULT CALLBACK proc(HWND hwnd, UINT message, WPARAM w, LPARAM l) noexcept {
        if (message == WM_NCCREATE) {
            auto p = reinterpret_cast<CREATESTRUCTW*>(l)->lpCreateParams;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(p));
        }
        auto* self = reinterpret_cast<Domain*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (!self) return DefWindowProcW(hwnd, message, w, l);
        if (message == replyDoneMessage) {
            self->reapReplies();
            return 0;
        }
        if (message == WM_RENDERFORMAT) {
            self->expander.renderFormat(static_cast<UINT>(w));
            return 0;
        }
        if (message == WM_RENDERALLFORMATS) {
            self->expander.renderAllFormats();
            return 0;
        }
        if (message == TemporaryPaste::ready) {
            if (!self->suspended) self->expander.restore(w);
            return 0;
        }
        if (self->suspended) return DefWindowProcW(hwnd, message, w, l);
        try {
            if (message == queueMessage || message == queueExit || message == queueReleased ||
                message == queueReady || message == queueExpired) {
                self->queueEvent(message, w, l);
                return 0;
            }
            if (self->listening && (message == WM_CLIPBOARDUPDATE || message == retryMessage)) {
                self->clipboardChanged(message, w);
                return 0;
            }
            if ((message == Expander::change || message == Expander::verify) &&
                self->expanding && !self->handling) {
                self->handling = true;
                struct Reset { bool& value; ~Reset() { value = false; } } reset{self->handling};
                if (message == Expander::verify) self->expander.verifyFocus();
                else self->expander.changed();
                return 0;
            }
        } catch (...) {
            self->fault = true;
            return 0;
        }
        return DefWindowProcW(hwnd, message, w, l);
    }
    HWND sink() {
        if (window) return window;
        WNDCLASSW wc{};
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = L"CoopTools.ClipboardInput.v1";
        wc.lpfnWndProc = proc;
        check(RegisterClassW(&wc) || GetLastError() == ERROR_CLASS_ALREADY_EXISTS);
        window = CreateWindowExW(WS_EX_NOACTIVATE, wc.lpszClassName, L"", 0, 0, 0, 0, 0,
                                 HWND_MESSAGE, nullptr, wc.hInstance, this);
        check(window != nullptr);
        return window;
    }
    void setClipboardMonitoring(bool enabled) {
        if (enabled == listening) return;
        if (enabled) {
            sequence = GetClipboardSequenceNumber();
            check(AddClipboardFormatListener(sink()) != FALSE);
        } else {
            cancelRetry();
            RemoveClipboardFormatListener(window);
        }
        listening = enabled;
    }
    void configure(bool enabled) {
        if (!enabled) { expander.stop(); return; }
        if (!ole) ole = SUCCEEDED(OleInitialize(nullptr));
        check(ole);
        expander.configure(sink(), *store);
    }
    Status reply(ToolId owner, const Object& req, Produce produce) {
        const auto id = req.field("request", 32);
        require(id.size() == 32 && id.find_first_not_of("0123456789abcdefABCDEF") == id.npos);
        reapReplies();
        if (replies.size() >= 8) return Status::Busy;
        auto result = platform_win::create_user_pipe(L"Clipboard.v1." + detail::utf8ToUtf16(id));
        if (!result) return Status::Failed;
        replies.emplace_back(owner, std::move(result).value(), sink(), replyDoneMessage, std::move(produce));
        return Status::Ok;
    }
    Status reply(ToolId owner, const Object& req, std::string bytes) {
        require(bytes.size() <= maxPayload);
        return reply(owner, req, [data = std::move(bytes)](HANDLE) mutable { return std::move(data); });
    }
public:
    void unhook() noexcept {
        expanding = false;
        disarmHooks();
        expander.unhook();
    }
    ~Domain() {
        resetQueue();
        setClipboardMonitoring(false);
        expander.shutdown();
        cancelReplies();
        if (timer) CloseThreadpoolTimer(timer);
        if (window) DestroyWindow(window);
        if (ole) OleUninitialize();
    }
    void dismiss(ToolId id) noexcept {
        if (id == ToolId::Clipboard) previous = {};
        reapReplies();
    }
    void detach(ToolId id) noexcept {
        if (id == ToolId::Clipboard) {
            setClipboardMonitoring(false);
            monitoring = false;
            previous = {};
            resetQueue();
        } else {
            expanding = false;
            expander.stop();
        }
        cancelReplies(id);
    }
    void trim() noexcept {
        reapReplies();
        if (store) sqlite3_db_release_memory(store->db());
        history.requestTrim();
    }
    void power(PowerState state) noexcept {
        if (state != PowerState::Suspend && state != PowerState::Resume) return;
        const bool pause = state == PowerState::Suspend;
        if (pause == suspended) return;
        suspended = pause;
        previous = {};
        try {
            if (pause) resetQueue();
            setClipboardMonitoring(monitoring && !pause);
            configure(expanding && !pause);
            if (pause) cancelReplies();
        } catch (...) { fault = true; }
    }
    Status call(const Summon& command) {
        if (command.tool == ToolId::TextExpander && command.payload == "unhook") {
            unhook();
            return Status::Ok;
        }
        if (command.tool == ToolId::Clipboard && command.payload.starts_with("ignore_sequence ")) {
            const std::string_view rest = command.payload.substr(16);
            if (rest.empty()) return Status::InvalidArgument;
            DWORD seq{};
            const auto end = rest.data() + rest.size();
            const auto [ptr, ec] = std::from_chars(rest.data(), end, seq);
            if (ec != std::errc{} || ptr != end || seq == 0) return Status::InvalidArgument;
            ignoredSequence = seq;
            return Status::Ok;
        }
        if (handling || capturing || (suspended && command.payload != "stop")) return Status::Busy;
        const bool clip = command.tool == ToolId::Clipboard;
        const auto payload = command.payload;
        std::string op;
        std::optional<Object> obj;
        if (payload.empty() || payload == "show") op = "show";
        else if (payload == "warmup") return Status::Ok;
        else if (payload == "stop" || payload == "start" || payload == "next" ||
                 payload == "skip" || payload == "back" || payload == "loop") op = payload;
        else {
            if (!store) store.emplace(databasePath());
            obj.emplace(store->db(), payload);
            op = obj->field("op", 24);
        }
        if (op == "show") {
            if (!clip) return ShowPhrases();
            previous = platform_win::CaptureFocusSnapshot();
            return Status::Ok;
        }
        if (op == "stop") {
            detach(command.tool);
            return Status::Ok;
        }
        const bool readOnlyOp = op == "page" || op == "detail" || op == "rules" || op == "preview";
        if (!readOnlyOp && std::exchange(fault, false)) return Status::Failed;
        if (!store) store.emplace(databasePath());
        if (op == "start") {
            if (clip) { setClipboardMonitoring(true); monitoring = true; }
            else { configure(true); expanding = true; }
            return Status::Ok;
        }
        if (clip && op == "next") {
            if (!history.drainFor(250)) return Status::Busy;
            return advance(platform_win::CaptureFocusSnapshot());
        }
        if (clip && (op == "skip" || op == "back" || op == "loop")) {
            if (op == "loop") queue.loop = obj ? obj->flag("enabled", !queue.loop) : !queue.loop;
            else require(op == "skip" ? queue.skip() : queue.back());
            syncQueue();
            return Status::Ok;
        }
        require(obj.has_value());
        const auto& req = *obj;
        if (clip) {
            if (op == "detail") {
                const char* file = sqlite3_db_filename(store->db(), "main");
                check(file && *file);
                return reply(command.tool, req, [request = Detail(req), path = std::string(file)](HANDLE stop) {
                    return request.read(path, stop);
                });
            }
            if (op == "page") {
                const char* file = sqlite3_db_filename(store->db(), "main");
                check(file && *file);
                auto* writer = &history;
                return reply(command.tool, req, [writer, page = Page(req), path = std::string(file), snapshot = queue](HANDLE stop) {
                    writer->waitDrained(stop, 500);
                    return page.read(path, snapshot, stop);
                });
            }
            if (!history.drainFor(250)) return Status::Busy;
            if (op == "delete" || op == "clear") {
                if (op == "delete") queue.forget(store->remove(req));
                else {
                    store->clear(req);
                    try { queue.forget(store->missing(queue)); }
                    catch (...) { resetQueue(); throw; }
                }
                syncQueue(false);
            }
            else if (op == "queue" || op == "enqueue") {
                if (op == "queue") {
                    auto replacement = store->queue(req);
                    disarm();
                    queue = std::move(replacement);
                } else {
                    const auto id = req.number("id");
                    require(queue.total() < 1000);
                    store->get(id);
                    queue.ids.push_back(id);
                }
                syncQueue();
            }
            else if (op == "pin" || op == "rename" || op == "group") store->update(op, req);
            else if (op == "copy" || op == "paste" || op == "drag") {
                const auto target = previous;
                if (op == "paste" && !hideDrawer()) return Status::Busy;
                return deliver(sink(), target, store->get(req.number("id")), op);
            } else return Status::InvalidArgument;
        } else {
            if (op == "rules") return reply(command.tool, req, store->rules());
            if (op == "preview") return reply(command.tool, req, store->preview(req));
            if (op != "save" && op != "remove") return Status::InvalidArgument;
            store->editRule(op, req);
            if (expanding) configure(true);
        }
        return Status::Ok;
    }
};
class Adapter final : public IToolModule {
    std::shared_ptr<Domain> domain;
    ToolId id;
public:
    Adapter(std::shared_ptr<Domain> state, ToolId tool) : domain(std::move(state)), id(tool) {}
    ~Adapter() override { domain->detach(id); }
    Status OnSummon(const Summon& cmd) noexcept override {
        try { return domain->call(cmd); }
        catch (const std::invalid_argument&) { return Status::InvalidArgument; }
        catch (...) { return Status::Failed; }
    }
    void OnUnhook() noexcept override { domain->unhook(); }
    void OnDismiss() noexcept override { domain->dismiss(id); }
    void OnPowerStateChange(PowerState state) noexcept override { domain->power(state); }
    void OnTrimMemory(TrimLevel) noexcept override { domain->trim(); }
};
}
Status Register(CommandBus& bus) noexcept {
    try {
        auto state = std::make_shared<Domain>();
        auto clipboard = std::make_unique<Adapter>(state, ToolId::Clipboard);
        auto phrases = std::make_unique<Adapter>(state, ToolId::TextExpander);
        const auto first = bus.Register(ToolId::Clipboard, std::move(clipboard));
        if (first != Status::Ok) return first;
        const auto second = bus.Register(ToolId::TextExpander, std::move(phrases));
        if (second != Status::Ok) (void)bus.Unregister(ToolId::Clipboard);
        return second;
    } catch (...) { return Status::Failed; }
}
}
