// Purpose: UI command lifetimes and per-tool latest-request scheduling
// Entry: Register
// Layer: L4 search
// Thread: UI, asynchronous work on private workers
// Ownership: scoped handles and copied request data
// License: GPL-3.0
#include "../register.h"
#include "search.h"
#include "quicklook.h"
#include "user_index.h"
#include <optional>
namespace coop::search_omni {
namespace {
class Module final : public IToolModule {
    CommandBus& bus;
    std::shared_ptr<Engine> engine;
    Broker broker;
    SearchCancellation cancel;
    struct Work { Request request; Token token; std::shared_ptr<UniqueHandle> abort; };
    std::shared_ptr<UniqueHandle> active;
    void cancelWork() noexcept {
        if(active) SetEvent(active->get());
        active.reset();
        pending.reset();
    }
    std::mutex lock;
    std::condition_variable_any ready;
    std::optional<Work> pending;
    std::jthread worker;
    void process(std::stop_token stop) {
        while(!stop.stop_requested()) {
            std::unique_lock guard(lock);
            if(!ready.wait(guard,stop,[this]{return pending.has_value();})) break;
            auto work=std::move(*pending);
            pending.reset();
            guard.unlock();
            try {
                auto result=engine->run(work.request,work.token);
                if(!work.token.cancelled()) publish(work.abort->get(),work.request.reply,std::move(result));
            } catch(...) {
                try { if(!work.token.cancelled()) publish(work.abort->get(),work.request.reply,R"({"ok":false,"error":"failed"})"); } catch(...) {}
            }
        }
    }
public:
    Module(CommandBus& b,std::shared_ptr<Engine> e):bus(b),engine(std::move(e)){}
    ~Module() override { OnDismiss(); }
    Status OnSummon(const Summon& cmd) noexcept override {
        try {
            if(cmd.tool==ToolId::FileSearch && cmd.payload=="serve") {
                if(!broker.start(engine)) return Status::Failed;
                engine->users->syncExcludedDriveMask(engine->volumes->ownedDriveMask());
                engine->users->startDefaultPreindex();
                return Status::Ok;
            }
            if(cmd.tool==ToolId::FileSearch && cmd.payload=="index.mft") {
                if(!engine->volumes->start()) return Status::Failed;
                engine->users->syncExcludedDriveMask(engine->volumes->ownedDriveMask());
                return Status::Ok;
            }
            if(cmd.tool==ToolId::FileSearch && cmd.payload=="index.stop") {
                engine->volumes->clear();
                engine->users->setExcludedDriveMask(0);
                engine->users->stopPreindex(true);
                return Status::Ok;
            }
            auto query=parse(cmd.payload,cmd.tool);
            if(cmd.tool==ToolId::QuickLook) {
                if(!safe(query.query)) return Status::InvalidArgument;
                const auto path=extended(query.query);
                // Hosts without a GPUI shell can still delegate images to the standalone viewer.
                if(!hasPreviewLauncher() && imagePreview(query.query)) {
                    if(fixtureRoot() && !checkedFile(path)) return Status::InvalidArgument;
                    auto payload=utf8(query.query);
                    OnDismiss();
                    return bus.Dispatch(Summon{ToolId::PhotoViewer,payload});
                }
                OnDismiss();
                return quickLook(query.query);
            }
            std::lock_guard guard(lock);
            if(!worker.joinable()) worker=std::jthread([this](std::stop_token stop){process(stop);});
            auto abort=std::make_shared<UniqueHandle>(CreateEventW(nullptr,TRUE,FALSE,nullptr));
            if(!*abort) return Status::Failed;
            cancelWork();
            active=abort;
            pending=Work{std::move(query),cancel.next(),std::move(abort)};
            ready.notify_one();
            return Status::Ok;
        } catch(...) {return Status::InvalidArgument;}
    }
    void OnDismiss() noexcept override {
        std::lock_guard guard(lock);
        cancelWork();
        cancel.next();
    }
    void OnTrimMemory(TrimLevel level) noexcept override {
        if(level==TrimLevel::Critical) OnDismiss();
        if(level!=TrimLevel::Idle) engine->users->trim();
    }
    void OnPowerStateChange(PowerState state) noexcept override {if(state==PowerState::Suspend) OnDismiss();}
};
}
Status Register(CommandBus& bus) noexcept {
    constexpr ToolId ids[]{ToolId::FileSearch,ToolId::ContentSearch,ToolId::Launcher,ToolId::QuickLook};
    size_t count{};
    Status state=Status::Failed;
    try {
        auto engine=std::make_shared<Engine>();
        for(auto id:ids) {
            state=bus.Register(id,std::make_unique<Module>(bus,engine));
            if(state!=Status::Ok) break;
            ++count;
        }
    } catch(...) {state=Status::Failed;}
    if(state!=Status::Ok) while(count) (void)bus.Unregister(ids[--count]);
    return state;
}
}
