// Purpose: SID-restricted kernel requests and GPUI events
// Entry: Kernel::dispatch, Shell::show
// Layer: L5
// Thread: Worker I/O and process management, UI command dispatch
// Ownership: Cancel and drain overlapped operations before releasing buffers
// License: GPL-3.0
#include "host.h"
#include <coop/PhysicalInput.h>
#include <stdexcept>

namespace coop::host {
UniqueHandle event(bool manual) {
    UniqueHandle handle(CreateEventW(nullptr, manual, FALSE, nullptr));
    if (!handle) throw std::runtime_error("CreateEvent");
    return handle;
}
UniqueHandle server(std::wstring_view endpoint) {
    auto pipe = platform_win::create_user_pipe(endpoint);
    if (!pipe) throw std::system_error(static_cast<int>(pipe.error()), std::system_category());
    return std::move(pipe).value();
}
std::wstring pipe_name(std::wstring_view endpoint) {
    return LR"(\\.\pipe\CoopTools.)" + std::wstring(endpoint);
}

namespace {
// File paths and drawer subpages travel over the authenticated event pipe.
constexpr bool needs_event(View view) noexcept {
    return view == View::Ocr || view == View::QuickLook || view == View::Phrases ||
           view == View::Tray || view >= View::Translate;
}

// The process handle is retained for the entire session. Never authorize a PID
// supplied by the pipe alone, a stale connection, or ASFW_ANY.
bool verify_shell(HANDLE pipe, HANDLE process, DWORD child, std::optional<View> show) noexcept {
    ULONG client{};
    if (!child || child == ASFW_ANY || GetProcessId(process) != child ||
        !GetNamedPipeClientProcessId(pipe, &client) || client != child ||
        !PeekNamedPipe(pipe, nullptr, 0, nullptr, nullptr, nullptr) ||
        WaitForSingleObject(process, 0) != WAIT_TIMEOUT) return false;
    // Denial is not a transport failure. Deliver the show request once and
    // let the window signal attention if Windows refuses foreground activation.
    if (show) {
        // Preserve Windows' decision and the single authenticated target. In
        // the opt-in diagnostic record only the immediate error, never the
        // event payload, target title, or foreground owner's identity.
        if (HotkeyDiag::enabled()) SetLastError(ERROR_SUCCESS);
        if (!AllowSetForegroundWindow(child)) {
            const DWORD error=GetLastError();
            HotkeyDiag::mark(Stage::shell_grant_denied,view_tool(*show),error);
        }
    }
    return true;
}

bool no_visible_window(DWORD child) noexcept {
    // An incomplete enumeration (including a visible window with unknown owner)
    // is not proof that the child is hidden.
    return EnumWindows([](HWND window, LPARAM target) -> BOOL {
        if (!IsWindowVisible(window)) return TRUE;
        DWORD owner{};
        return GetWindowThreadProcessId(window, &owner) && owner != static_cast<DWORD>(target);
    }, static_cast<LPARAM>(child)) != FALSE;
}

class Operation {
    HANDLE pipe_;
    UniqueHandle ready_{event()};
    OVERLAPPED ov_{};
    bool pending_{};
public:
    explicit Operation(HANDLE pipe) : pipe_(pipe) { ov_.hEvent = ready_.get(); }
    ~Operation() {
        if (pending_) {
            CancelIoEx(pipe_, &ov_);
            DWORD ignored{};
            GetOverlappedResult(pipe_, &ov_, &ignored, TRUE);
        }
    }
    OVERLAPPED* get() { return &ov_; }
    HANDLE signal() const { return ready_.get(); }
    bool pending() { return pending_ = GetLastError() == ERROR_IO_PENDING; }
    bool complete(HANDLE stop, DWORD timeout, DWORD& bytes) {
        HANDLE signals[]{stop, signal()};
        if (WaitForMultipleObjects(2, signals, FALSE, timeout) != WAIT_OBJECT_0 + 1) return false;
        pending_ = false;
        return GetOverlappedResult(pipe_, &ov_, &bytes, FALSE) != FALSE;
    }
};
bool connect_client(HANDLE pipe, HANDLE stop, DWORD& error) {
    error = ERROR_SUCCESS;
    Operation op(pipe);
    if (ConnectNamedPipe(pipe, op.get())) return true;
    error = GetLastError();
    if (error == ERROR_PIPE_CONNECTED) {
        error = ERROR_SUCCESS;
        return true;
    }
    DWORD ignored{};
    if (!op.pending()) return false;
    if (op.complete(stop, INFINITE, ignored)) {
        error = ERROR_SUCCESS;
        return true;
    }
    error = GetLastError();
    return false;
}
bool transfer(HANDLE pipe, HANDLE stop, void* data, size_t size, bool write = false,
              ULONGLONG deadline = GetTickCount64() + 5000) {
    auto cursor = static_cast<uint8_t*>(data);
    while (size) {
        const auto now = GetTickCount64();
        if (now >= deadline || WaitForSingleObject(stop, 0) != WAIT_TIMEOUT) return false;
        Operation op(pipe);
        DWORD bytes{};
        auto count = static_cast<DWORD>(size);
        BOOL ok = write ? WriteFile(pipe, cursor, count, &bytes, op.get())
                        : ReadFile(pipe, cursor, count, &bytes, op.get());
        if (!ok && (!op.pending() || !op.complete(stop, static_cast<DWORD>(deadline-now), bytes))) return false;
        if (!bytes) return false;
        cursor += bytes;
        size -= bytes;
    }
    return true;
}
}
Kernel::Kernel(std::wstring_view endpoint) : pipe_(server(endpoint)) {}
void Kernel::start(HWND window) {
    // A nested UI pump must never consume frame_ready before the route is bound.
    if (worker_.joinable() || !GetWindowLongPtrW(window, GWLP_USERDATA))
        throw std::logic_error("kernel window binding");
    worker_ = std::thread([this, window] {
        try { run(window); } catch (...) { PostMessageW(window, ipc_error, 0, 0); }
    });
}
Kernel::~Kernel() {
    if (!worker_.joinable()) return;
    SetEvent(stop_.get());
    worker_.join();
    // A stop while waiting for UI dispatch bypasses run()'s normal disconnect.
    (void)DisconnectNamedPipe(pipe_.get());
}
void Kernel::run(HWND window) {
    constexpr DWORD firstByteTimeoutMs = 2000;
    constexpr DWORD dispatchTimeoutMs = 5000;
    std::vector<uint8_t> frame;
    while (WaitForSingleObject(stop_.get(), 0) == WAIT_TIMEOUT) {
        DWORD error{};
        if (!connect_client(pipe_.get(), stop_.get(), error)) {
            if (WaitForSingleObject(stop_.get(), 0) == WAIT_OBJECT_0) return;
            if (error == ERROR_NO_DATA || error == ERROR_BROKEN_PIPE) {
                DisconnectNamedPipe(pipe_.get());
                continue;
            }
            throw std::runtime_error("kernel connect");
        }
        for (;;) {
            frame.resize(COOP_HEADER_BYTES);
            Operation first(pipe_.get());
            DWORD bytes{};
            if (!ReadFile(pipe_.get(), frame.data(), 1, &bytes, first.get()) &&
                (!first.pending() || !first.complete(stop_.get(), firstByteTimeoutMs, bytes))) break;
            // Bound idle connections so one slow peer cannot starve the single pipe instance.
            struct Transfer {
                TransferActivity& active;
                HWND window;
                ~Transfer() { if (active.end()) PostMessageW(window, frame_idle, 0, 0); }
            } transferScope{transfer_, window};
            transfer_.begin();
            if (bytes != 1 || !transfer(pipe_.get(), stop_.get(), frame.data()+1, frame.size()-1)) break;
            uint32_t size{};
            memcpy(&size, frame.data()+16, sizeof(size));
            if (size > COOP_MAX_PAYLOAD) break;
            frame.resize(COOP_HEADER_BYTES + size);
            if (!transfer(pipe_.get(), stop_.get(), frame.data()+COOP_HEADER_BYTES, size)) break;
            physical_input::Header header;
            memcpy(&header,frame.data(),sizeof(header));
            if(header.command==physical_input::st01::command) {
                physical_input::St01Ticket ticket;
                if(!physical_input::armSt01(pipe_.get(),header,frame.data()+COOP_HEADER_BYTES,size,ticket)) break;
                struct End {
                    bool finished{};
                    ~End(){if(!finished) physical_input::receiver.st01Scope.failed=true;physical_input::disarm();}
                } end;
                header.command=COOP_ACK;
                header.length=(ticket.count+(ticket.action==1?2u:0u))*DWORD(sizeof(ULONG_PTR));
                if(transfer(pipe_.get(),stop_.get(),&header,sizeof(header),true,ticket.expires) &&
                   transfer(pipe_.get(),stop_.get(),ticket.tags,header.length,true,ticket.expires)) {
                    // No action is ever emitted here. A completed receipt is a
                    // read-back of the live hook ledger, not a self-issued pass.
                    bool snapshotSent=false;
                    BYTE op{};
                    while(transfer(pipe_.get(),stop_.get(),&op,1,false,ticket.expires)) {
                        if(op==1){end.finished=snapshotSent;break;}
                        if(op!=2) break;
                        BYTE receipt[physical_input::altSpaceReceiptBytes]{};
                        const DWORD length=ticket.action==1?DWORD(sizeof(receipt)):ticket.count;
                        if(!physical_input::st01Receipt(pipe_.get(),ticket,receipt,length) ||
                           !transfer(pipe_.get(),stop_.get(),receipt,length,true,ticket.expires)) break;
                        snapshotSent=ticket.action!=1 || (receipt[4]==2 && receipt[5]==2 && !receipt[6] && !receipt[7] &&
                            (receipt[0]&1) && (receipt[1]&1) && (receipt[2]&1) && (receipt[3]&1));
                    }
                }
                break;
            }
            if(header.command==physical_input::verifier_alt_space) {
                physical_input::AltSpacePipeTicket ticket;
                if(!physical_input::armAltSpaceVerifier(pipe_.get(),header,frame.data()+COOP_HEADER_BYTES,size,ticket))
                    break;
                struct End { ~End(){physical_input::disarm();} } end;
                header.command=COOP_ACK;
                header.length=DWORD(sizeof(ticket.tags));
                if(transfer(pipe_.get(),stop_.get(),&header,sizeof(header),true,ticket.expires) &&
                   transfer(pipe_.get(),stop_.get(),ticket.tags,header.length,true,ticket.expires)) {
                    BYTE op{};
                    while(transfer(pipe_.get(),stop_.get(),&op,1,false,ticket.expires) && op==2) {
                        BYTE receipt[physical_input::altSpaceReceiptBytes]{};
                        if(!physical_input::readAltSpaceVerifierReceipt(pipe_.get(),ticket,receipt,DWORD(sizeof(receipt))) ||
                           !transfer(pipe_.get(),stop_.get(),receipt,sizeof(receipt),true,ticket.expires)) break;
                    }
                }
                break;
            }

            if (header.command==physical_input::verifier_nonce) {
                if(header.magic!=0x504f4f43 || header.version!=1 || header.tool || header.status ||
                   size%sizeof(DWORD) || !physical_input::arm(pipe_.get(),frame.data()+COOP_HEADER_BYTES,
                                                              size/sizeof(DWORD))) break;
                // Keep this short transaction open through SendInput. The hooks
                // run on separate threads, and never perform pipe I/O.
                struct End { ~End(){ physical_input::disarm(); } } end;
                auto& r=physical_input::receiver;
                header.command=COOP_ACK;
                header.length=r.count*DWORD(sizeof(ULONG_PTR));
                if(transfer(pipe_.get(),stop_.get(),&header,sizeof(header),true,r.expires) &&
                   transfer(pipe_.get(),stop_.get(),r.nonce,header.length,true,r.expires)) {
                    BYTE op{};
                    while(transfer(pipe_.get(),stop_.get(),&op,1,false,r.expires) && op==2 &&
                          WaitForSingleObject(r.parent,0)==WAIT_TIMEOUT) {
                        BYTE receipt[physical_input::maxBatch]{};
                        for(DWORD i=0;i<r.count;++i)
                            receipt[i]=BYTE(InterlockedCompareExchange(&r.seen[i],0,0));
                        if(!transfer(pipe_.get(),stop_.get(),receipt,r.count,true,r.expires)) break;
                    }
                }
                break;
            }
            auto slot = std::make_shared<PendingFrame>();
            if (!GetNamedPipeClientProcessId(pipe_.get(), &slot->clientPid)) slot->clientPid = 0;
            slot->request.swap(frame);
            {
                std::lock_guard guard(inflightMutex_);
                inflight_ = slot;
            }
            if (!PostMessageW(window, frame_ready, 0, 0)) {
                const DWORD postError = GetLastError();
                {
                    std::lock_guard guard(inflightMutex_);
                    if (inflight_ == slot) inflight_.reset();
                }
                if (postError == ERROR_NOT_ENOUGH_QUOTA && IsWindow(window)) break;
                throw std::runtime_error("UI handoff");
            }
            HANDLE signals[]{stop_.get(), slot->done.get()};
            const DWORD waited = WaitForMultipleObjects(2, signals, FALSE, dispatchTimeoutMs);
            if (waited != WAIT_OBJECT_0 + 1) {
                auto expected = PendingFrame::State::Queued;
                slot->state.compare_exchange_strong(expected, PendingFrame::State::TimedOut,
                                                    std::memory_order_acq_rel);
                {
                    std::lock_guard guard(inflightMutex_);
                    if (inflight_ == slot) inflight_.reset();
                }
                if (waited == WAIT_OBJECT_0) return;
                break;
            }
            // The UI finished writing slot->reply and no longer touches slot->request.
            frame.swap(slot->request);
            releaseLargeFrame(frame);
            if (!slot->replyLength || !transfer(pipe_.get(), stop_.get(), slot->reply.data(), slot->replyLength, true)) break;
        }
        // Also cover a disconnect partway through a large payload.
        releaseLargeFrame(frame);
        DisconnectNamedPipe(pipe_.get());
    }
}
bool Shell::ownsClient(HANDLE pipe, ULONG expectedPid) noexcept {
    std::lock_guard guard(mutex_);
    if (!liveProcess_) return false;
    const DWORD pid = GetProcessId(liveProcess_);
    if (expectedPid && pid != expectedPid) return false;
    return verify_shell(pipe, liveProcess_, pid, {});
}

bool Kernel::dispatch(CommandBus& bus, RuntimeSettings* settings, Shell* shell) noexcept {
    std::shared_ptr<PendingFrame> slot;
    {
        std::lock_guard guard(inflightMutex_);
        slot = std::move(inflight_);
    }
    if (!slot) return false;
    auto expected = PendingFrame::State::Queued;
    if (!slot->state.compare_exchange_strong(expected, PendingFrame::State::Running,
                                             std::memory_order_acq_rel)) {
        return false;
    }
    const auto request = DecodeCommand(slot->request);
    slot->replyLength = 0;
    if (request) {
        const auto* summon = std::get_if<Summon>(&request->command);
        const bool integration = summon && summon->tool == ToolId::CliMcp &&
                                 !summon->payload.empty() && summon->payload != "--help";
        const auto status = integration && (!slot->clientPid || !shell || !shell->ownsClient(pipe_.get(), slot->clientPid))
                          ? Status::Unsupported
                          : settings && summon ? settings->dispatch(bus, *summon)
                                               : bus.Dispatch(request->command);
        slot->replyLength = EncodeReply(request->sequence, status, slot->reply);
    }
    // A Dismiss can destroy a tool synchronously inside the host's own window procedure.
    const bool dismissed = request && std::holds_alternative<Dismiss>(request->command);
    slot->state.store(PendingFrame::State::Done, std::memory_order_release);
    SetEvent(slot->done.get());
    return dismissed;
}

void Shell::requestStop() noexcept {
    SetEvent(stop_.get());
}

Shell::~Shell() {
    requestStop();
    if (worker_.joinable()) worker_.join();
}

bool Shell::enqueue(std::optional<Request> request) {
    if (WaitForSingleObject(stop_.get(), 0) != WAIT_TIMEOUT) return false;
    if (!worker_.joinable()) worker_ = std::thread(&Shell::run, this);
    std::lock_guard guard(mutex_);
    if (WaitForSingleObject(stop_.get(), 0) != WAIT_TIMEOUT) return false;
    if (request) {
        // Only coalesce adjacent identical targets. A -> B -> A is intentional.
        if (!pending_.empty() && pending_.back().line == request->line) return true;
        if (pending_.size() == maxPending) return false;
        pending_.push_back(std::move(*request));
    } else if (gate_.state() != Gate::State::Idle) return true;
    if (!schedule()) {
        if (request) pending_.pop_back();
        return false;
    }
    exited_ = 0;
    return true;
}

// Under mutex_: one launch reservation, transferred to the worker on wake.
// Later sends share its event pipe, including while the child is connecting.
bool Shell::schedule() {
    auto lease = gate_.try_open();
    if (!SetEvent(wake_.get())) return false;
    if (lease) opening_ = std::move(lease);
    return true;
}

bool Shell::show(View view, std::wstring_view path) {
    if (view == View::QuickLook && path.empty()) return false;
    Request request{view, view == View::Search ? "show search" :
                          view == View::Clipboard ? "show clipboard" :
                          view == View::Tray ? "show tray" :
                          view == View::Phrases ? "show phrases" :
                          view == View::QuickLook ? "show quicklook" :
                          view == View::Translate ? "show translator" :
                          view == View::TodoSync ? "show todo" :
                          view == View::Workspaces ? "show workspaces" :
                          view == View::SuperPanel ? "show superpanel" :
                          view == View::LuaAutomation ? "show luapicker" :
                          view == View::PhotoViewer ? "show photopicker" :
                          view == View::FileLocksmith ? "show scanpicker" :
                          view == View::Launcher ? "show palette" :
                          view == View::Ocr ? "show ocr" : "show home"};
    if (view==View::Translate && !path.empty()) {
        if (path.size()>8192) return false;
        request.line+=' ';
        auto appendHex = [&](wchar_t unit) {
            for (int shift=12;shift>=0;shift-=4) request.line+="0123456789abcdef"[(unit>>shift)&15];
        };
        for (size_t i = 0; i < path.size(); ++i) {
            const wchar_t unit = path[i];
            if (unit >= 0xD800 && unit <= 0xDBFF) {
                if (i + 1 < path.size() && path[i + 1] >= 0xDC00 && path[i + 1] <= 0xDFFF) {
                    appendHex(unit);
                    appendHex(path[++i]);
                } else if (i + 1 < path.size()) {
                    appendHex(0xFFFD);
                }
            } else if (unit >= 0xDC00 && unit <= 0xDFFF) {
                appendHex(0xFFFD);
            } else {
                appendHex(unit);
            }
        }
    } else if (!path.empty()) {
        if ((view != View::Ocr && view != View::QuickLook) || path.size() >= 32768 ||
            path.find_first_of(L"\r\n\0\"", 0, 4) != path.npos ||
            path.starts_with(LR"(\\.\)") || !fs::path(path).is_absolute()) return false;
        const int needed = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, path.data(),
            static_cast<int>(path.size()), nullptr, 0, nullptr, nullptr);
        if (needed <= 0 || needed > 131072) return false;
        std::string encoded(static_cast<size_t>(needed), '\0');
        if (WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, path.data(),
            static_cast<int>(path.size()), encoded.data(), needed, nullptr, nullptr) != needed)
            return false;
        request.line += ' ';
        request.line.append(encoded);
    }
    request.line += '\n';
    return enqueue(std::move(request));
}

void Shell::hotkeysChanged(std::string line) {
    // Retain the latest state for a cold shell or reconnect. Never launch for settings.
    std::lock_guard guard(mutex_);
    hotkeyEvent_ = std::move(line);
    if (!worker_.joinable()) return;
    hotkeys_ = true;
    SetEvent(wake_.get());
}

ShellExit Shell::exited(DWORD pid) {
    std::lock_guard guard(mutex_);
    if (!pid || exited_ != pid) return ShellExit::Stale;
    exited_ = 0;
    return failed_ ? ShellExit::Failed : ShellExit::Clean;
}

void Shell::run() noexcept {
    HANDLE signals[]{stop_.get(), wake_.get()};
    while (WaitForMultipleObjects(2, signals, FALSE, INFINITE) == WAIT_OBJECT_0 + 1) {
        Gate::Lease lease;
        std::optional<View> first;
        {
            std::lock_guard guard(mutex_);
            if (!opening_) continue;
            lease = std::move(opening_);
            if (!pending_.empty()) {
                first = pending_.front().view;
                pending_.front().launched = true;
            }
            hotkeys_ = false;
        }
        Exit result;
        try { result = session(first, lease); }
        catch (...) { result.failed = true; }
        std::lock_guard guard(mutex_);
        lease.reset(); // Child, job and pipe handles have been released.
        if (WaitForSingleObject(stop_.get(), 0) != WAIT_TIMEOUT) {
            opening_.reset();
            return;
        }
        if (!pending_.empty() && pending_.front().launched) {
            // Never retry a failed cold launch indefinitely. Preserve later targets.
            // A visible child can exit cleanly before the pipe handshake.
            if (needs_event(pending_.front().view)) result.failed = true;
            pending_.pop_front();
        }
        if (!pending_.empty()) {
            if (!schedule() || result.failed) PostMessageW(window_, ipc_error, 3, 0);
        } else if (result.child) {
            exited_ = result.child;
            failed_ = result.failed;
            PostMessageW(window_, shell_exit, result.child, 0);
        } else if (result.failed) {
            PostMessageW(window_, ipc_error, 3, 0);
        }
    }
    std::lock_guard guard(mutex_);
    opening_.reset();
}

Shell::Exit Shell::session(std::optional<View> first, Gate::Lease& lease) {
    const bool warm = !fs::is_regular_file(paths_.data/L"destroy_ui.flag");
    if (!warm && !first) return {};
    const bool hidden = !first || needs_event(*first);
    const auto view = hidden ? View::Home : *first;
    const auto pid = std::to_wstring(GetCurrentProcessId());
    const auto endpoint = L"Events.v1." + pid;
    auto pipe = server(endpoint);
    UniqueHandle job(CreateJobObjectW(nullptr, nullptr));
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!job || !SetInformationJobObject(job.get(), JobObjectExtendedLimitInformation,
                                         &limits, sizeof(limits))) throw std::runtime_error("shell job");
    std::vector<std::wstring> args{L"--host-pid", pid, L"--kernel-pipe", pipe_name(kernel_),
                      L"--event-pipe", pipe_name(endpoint), L"--view",
                      view == View::Search ? L"search" : view == View::Clipboard ? L"clipboard" : L"home",
                      L"--data-dir", paths_.data.native()};
    if (paths_.portable) args.push_back(L"--portable-dir=" + paths_.bin.native());
    if (view == View::Search) args.emplace_back(L"--surface=search");
    if (view == View::Clipboard) args.emplace_back(L"--surface=clipboard");
    if (warm) args.emplace_back(L"--warm-standby");
    if (hidden) args.emplace_back(L"--start-hidden");
    auto process = start(paths_.bin/L"CoopTools_GpuiShell.exe", args, job.get());
    if (!process) throw std::runtime_error("shell start");
    struct Reap {
        UniqueHandle& job;
        UniqueHandle& process;
        ~Reap() {
            if (process && WaitForSingleObject(process.get(), 0) == WAIT_TIMEOUT) {
                job.reset();
                (void)WaitForSingleObject(process.get(), 250);
            }
        }
    } reap{job, process};
    if(!physical_input::st01::retainShell(physical_input::receiver.st01Scope,process.get())) throw std::runtime_error("ST01 shell identity");
    struct Closing {
        Gate::Lease& lease;
        Shell& shell;
        ~Closing() {
            std::lock_guard guard(shell.mutex_);
            shell.liveProcess_ = nullptr;
            shell.livePid_ = 0;
            lease.begin_close();
        }
    } closing{lease, *this};
    const DWORD child = GetProcessId(process.get());
    if (!child || child == ASFW_ANY) throw std::runtime_error("shell identity");
    {
        std::lock_guard guard(mutex_);
        liveProcess_ = process.get();
        livePid_ = child;
    }
    HANDLE signals[]{stop_.get(), process.get()};
    bool reconnect = false;
    while (WaitForMultipleObjects(2, signals, FALSE, 0) == WAIT_TIMEOUT) {
        Operation op(pipe.get());
        if (!ConnectNamedPipe(pipe.get(), op.get()) && GetLastError() != ERROR_PIPE_CONNECTED) {
            if (GetLastError() == ERROR_NO_DATA) {
                DisconnectNamedPipe(pipe.get());
                continue;
            }
            if (!op.pending()) throw std::runtime_error("events connect");
            HANDLE all[]{signals[0], signals[1], op.signal()};
            DWORD ready = WaitForMultipleObjects(3, all, FALSE, handshakeWarningMs_);
            if (ready == WAIT_TIMEOUT) {
                PostMessageW(window_, ipc_error, 2, child);
                // Only a speculative prewarm may be abandoned. A cold user
                // request, visible launch or previously connected shell keeps
                // the original wait, rather than losing an explicit target.
                if (!first && !reconnect) {
                    // A visible window or inconclusive enumeration can be
                    // transient. Keep waiting interruptibly and recheck.
                    while ((ready = WaitForMultipleObjects(3, all, FALSE, handshakeWarningMs_)) == WAIT_TIMEOUT) {
                        const bool hiddenNow = visibilityProbe_ ? visibilityProbe_(child) : no_visible_window(child);
                        if (!hiddenNow) continue;
                        // Prefer shutdown, exit or a concurrently completed
                        // handshake. Otherwise unwind the owned job and pipe;
                        // run() retains any show requests queued during prewarm.
                        ready = WaitForMultipleObjects(3, all, FALSE, 0);
                        if (ready == WAIT_TIMEOUT) return {child, true};
                        break;
                    }
                }
                if (ready == WAIT_TIMEOUT)
                    ready = WaitForMultipleObjects(3, all, FALSE, INFINITE);
            }
            if (ready != WAIT_OBJECT_0+2) break;
            DWORD ignored{};
            if (!op.complete(stop_.get(), 0, ignored)) {
                DisconnectNamedPipe(pipe.get());
                continue;
            }
        }
        // Initial visible launches have no show event. Never repeat this
        // grant for a reconnect or for a hidden warmup.
        const auto initial = !reconnect && !hidden ? std::optional{view} : std::nullopt;
        if (verify_shell(pipe.get(), process.get(), child, initial)) {
            {
                std::lock_guard guard(mutex_);
                if (!reconnect) {
                    lease.activate();
                    // A visible first view was passed on the command line.
                    if (!hidden) pending_.pop_front();
                }
                if (!hotkeyEvent_.empty() && (reconnect || hotkeyEvent_ != "hotkeys\n"))
                    hotkeys_ = true;
                if (!pending_.empty() || hotkeys_) SetEvent(wake_.get());
            }
            reconnect = true;
            serve(pipe.get(), process.get(), child, lease);
        }
        DisconnectNamedPipe(pipe.get());
    }
    if (WaitForMultipleObjects(2, signals, FALSE, 0) != WAIT_OBJECT_0 + 1) return {};
    DWORD code{};
    const bool failed = !GetExitCodeProcess(process.get(), &code) || code != 0;
    return {child, failed};
}

void Shell::serve(HANDLE pipe, HANDLE process, DWORD child, Gate::Lease& lease) {
    // One outstanding read covers the whole connection, including bursts of switches.
    char unexpected{};
    Operation read(pipe);
    if (ReadFile(pipe, &unexpected, 1, nullptr, read.get()) || !read.pending()) return;
    HANDLE signals[]{stop_.get(), process, read.signal(), wake_.get()};
    for (;;) {
        DWORD index = WaitForMultipleObjects(4, signals, FALSE, INFINITE);
        if (index == WAIT_OBJECT_0) {
            lease.begin_close();
            char quit[] = "quit\n";
            (void)transfer(pipe, process, quit, sizeof(quit)-1, true, GetTickCount64() + 300);
            (void)WaitForSingleObject(process, 600);
            return;
        }
        if (index != WAIT_OBJECT_0 + 3) return;
        // Only this worker removes entries. Appending to a deque preserves references.
        Request* request{};
        std::string changed;
        {
            std::lock_guard guard(mutex_);
            if (!pending_.empty()) request = &pending_.front();
            if (std::exchange(hotkeys_, false)) changed = hotkeyEvent_;
        }
        if (!changed.empty() && !transfer(pipe, stop_.get(), changed.data(), changed.size(), true)) {
            std::lock_guard guard(mutex_);
            hotkeys_ = true;
            return;
        }
        if (request) {
            const auto started = HotkeyDiag::now();
            const auto tool = view_tool(request->view);
            const bool connected = verify_shell(pipe, process, child, request->view);
            HotkeyDiag::mark(Stage::pipe_write, tool);
            const bool written = connected &&
                transfer(pipe, stop_.get(), request->line.data(), request->line.size(), true);
            HotkeyDiag::mark(Stage::pipe_done, tool, written ? 0u : 1u, started);
            if (!written) return;
            std::lock_guard guard(mutex_);
            pending_.pop_front();
            if (!pending_.empty()) SetEvent(wake_.get());
        }
    }
}
}
