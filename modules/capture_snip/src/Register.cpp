// Purpose: Transactional CommandBus registration and lifetime
// Entry: Register
// Layer: L4 capture_snip
// Thread: UI thread
// Ownership: session-local resources
// License: GPL-3.0
#include "../register.h"
#include "Overlay.h"
namespace coop::capture_snip {
namespace {
struct Handler final : IToolModule {
    std::shared_ptr<Overlay> session;
    bool primary{true};
    explicit Handler(std::shared_ptr<Overlay> s, bool ownLifecycle = true)
        : session(std::move(s)), primary(ownLifecycle) {}
    Status OnSummon(const Summon &request) noexcept override {
        try {
            if (request.tool == ToolId::Snip && request.payload == "warmup") {
                if (!session->wnd) {
                    session->prepareWarmWindow();
                    if (session->warmWnd) session->capture.warmup(session->warmWnd, session->warmGen);
                    else session->capture.warmup();
                    session->hud.warmup();
                }
                return Status::Ok;
            }
            if (request.tool == ToolId::Annotation && !request.payload.empty()) {
                for (auto [name, action] :
                     {std::pair{"undo", Tool::Undo}, {"redo", Tool::Redo}, {"beauty", Tool::Beauty}}) {
                    if (request.payload == name) {
                        if (!session->crop.w || session->editing || session->dragging || session->exporting)
                            return Status::Busy;
                        if ((action == Tool::Undo && session->doc.past.empty()) ||
                            (action == Tool::Redo && session->doc.future.empty()))
                            return Status::InvalidArgument;
                        session->change(action);
                        return Status::Ok;
                    }
                }
            }
            CaptureSpan dispatch(CaptureTrace::begin(), "dispatch");
            if (session->wnd) {
                dispatch.hr = HRESULT_FROM_WIN32(ERROR_BUSY);
                return Status::Busy;
            }
            Image frame;
            std::swap(frame, session->replay);
            auto status = session->open(request.payload, std::move(frame), dispatch.trace);
            if (status != Status::Ok)
                dispatch.hr = status == Status::InvalidArgument ? E_INVALIDARG : E_FAIL;
            if (status == Status::Failed) session->feedback("common.failed", ui::ToastTone::Error);
            return status;
        } catch (...) {
            if (request.payload == "warmup") return Status::Failed;
            session->feedback("common.failed", ui::ToastTone::Error);
            session->close();
            return Status::Failed;
        }
    }
    void OnDismiss() noexcept override {
        if (primary) {
            session->releaseWarmWindow();
            session->close();
        }
    }
    void OnTrimMemory(TrimLevel level) noexcept override {
        if (!primary) return;
        session->releaseWarmWindow();
        session->reapOcrFiles(level == TrimLevel::Critical);
        session->capture.trim(level == TrimLevel::Idle ? TrimMode::Soft : TrimMode::Hard,
                              level == TrimLevel::Idle);
        if (level != TrimLevel::Idle) {
            // The renderer worker may be waiting for the UI lease. Release it
            // under pressure without losing an active edit's original image.
            if (session->unreadFrame) {
                try {
                    if (!session->ensureScreenPixels()) session->close();
                } catch (...) {
                    session->close();
                }
            }
            session->hud.reset();
            clearTextCache();
            if (level == TrimLevel::Critical) {
                session->refiner.reset();
                session->hud.icons.Reset();
                session->hud.lensText.Reset();
                session->hud.lensHex.Reset();
                session->hud.write.Reset();
                session->hud.factory.Reset();
            }
        }
    }
    void OnPowerStateChange(PowerState state) noexcept override {
        if (!primary) return;
        if (state == PowerState::Suspend || state == PowerState::Resume) {
            session->releaseWarmWindow();
            session->capture.trim(TrimMode::Hard, false);
        }
        if (state == PowerState::Suspend)
            session->close();
    }
};
} // namespace
Status Register(CommandBus &bus) noexcept {
    try {
        return registerSession(bus, std::make_shared<Overlay>());
    } catch (...) {
        return Status::Failed;
    }
}
Status registerSession(CommandBus &bus, const std::shared_ptr<Overlay> &shared) noexcept {
    try {
        auto a = std::make_unique<Handler>(shared, true), b = std::make_unique<Handler>(shared, false);
        auto status = bus.Register(ToolId::Snip, std::move(a));
        if (status != Status::Ok)
            return status;
        status = bus.Register(ToolId::Annotation, std::move(b));
        if (status != Status::Ok)
            (void)bus.Unregister(ToolId::Snip);
        else
            shared->bus = &bus;
        return status;
    } catch (...) {
        return Status::Failed;
    }
}
} // namespace coop::capture_snip
