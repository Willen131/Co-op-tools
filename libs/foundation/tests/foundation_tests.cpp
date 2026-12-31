// Purpose: Exercise storage, FIFO, contention and dump output
// Layer: L0 test
// Thread: Main plus joined producers and consumers
// Ownership: Writes only to CTest working directory
// Entry: main
// Contract: Assertions remain active in release

#include <coop/foundation.h>
#include <coop/SingleFlightGate.h>
#include <barrier>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <thread>
#include <vector>
#include <cstdio>

using namespace coop::foundation;
namespace fs = std::filesystem;
#define CHECK(test) do { if (!(test)) { std::fprintf(stderr,"line %d: %s\n",__LINE__,#test); return 1; } } while (false)

int main() {
    using State = SingleFlightGate::State;
    SingleFlightGate gate;
    {
        auto first = gate.try_open();
        CHECK(first && gate.state() == State::Opening && !gate.try_open());
        auto owner = std::move(first);
        CHECK(!first && !first.activate() && !first.begin_close());
        CHECK(owner.activate() && !owner.activate());
        CHECK(gate.state() == State::Active && !gate.try_open());
        CHECK(owner.begin_close() && !owner.begin_close() && !owner.activate());
        CHECK(gate.state() == State::Closing && !gate.try_open());
    }
    CHECK(gate.state() == State::Idle);
    {
        auto early = gate.try_open();
        CHECK(early && gate.state() == State::Opening);
    }
    CHECK(gate.state() == State::Idle);
    {
        auto closing = gate.try_open();
        CHECK(closing && closing.begin_close() && !closing.activate() && gate.state() == State::Closing);
        SingleFlightGate other;
        auto second = other.try_open();
        CHECK(second && other.state() == State::Opening);
        closing = std::move(second);
        CHECK(gate.state() == State::Idle && other.state() == State::Opening && !second);
    }
    CHECK(gate.state() == State::Idle);
    {
        constexpr int workers = 16;
        std::barrier start(workers);
        std::atomic_int admitted{};
        std::vector<std::jthread> racers;
        for (int i = 0; i < workers; ++i) {
            racers.emplace_back([&] {
                for (int round = 0; round < 20; ++round) {
                    start.arrive_and_wait();
                    auto lease = gate.try_open();
                    if (lease && lease.activate()) {
                        ++admitted;
                        std::this_thread::sleep_for(std::chrono::milliseconds(5));
                        lease.begin_close();
                    }
                    start.arrive_and_wait(); // Retain ownership through all attempts.
                }
            });
        }
        racers.clear();
        CHECK(admitted == 20 && gate.state() == State::Idle);
    }
    UniqueHandle h(CreateEventW(nullptr,FALSE,FALSE,nullptr));
    UniqueHandle other(std::move(h));
    CHECK(!h && other && SetEvent(other.get()));
    CHECK(WaitForSingleObject(other.get(),0) == WAIT_OBJECT_0);
    ScratchBuffer<64> scratch;
    void* data = scratch.arena().allocate(32,8);
    scratch.reset();
    CHECK(scratch.arena().allocate(32,8)==data);
    GenerationalHandle id{12,1};
    auto old = id;
    id.invalidate();
    CHECK(id && id != old);
    StringPool pool;
    const auto first = pool.intern("first");
    for (int i=0; i<500; ++i) pool.intern(std::to_string(i));
    CHECK(first.data()==pool.intern(std::string("first")).data() && pool.size()==501);
    SpscQueue<unsigned,2> spsc;
    unsigned n{};
    CHECK(spsc.try_push(1) && spsc.try_push(2) && !spsc.try_push(3));
    CHECK(spsc.try_pop(n) && n==1 && spsc.try_pop(n) && n==2 && !spsc.try_pop(n));
    MpmcQueue<unsigned,128> ring;
    constexpr unsigned total = 100000;
    std::vector<std::atomic_uint> seen(total);
    std::atomic_uint consumed{};
    std::vector<std::jthread> threads;
    for (unsigned i=0;i<4;++i) {
        threads.emplace_back([&,i] {
            for (unsigned v=i; v<total; v+=4) while (!ring.try_push(v)) std::this_thread::yield();
        });
        threads.emplace_back([&] {
            unsigned v;
            while (consumed.load()<total) {
                if (!ring.try_pop(v)) { std::this_thread::yield(); continue; }
                if (v>=total) std::abort();
                ++seen[v];
                ++consumed;
            }
        });
    }
    threads.clear();
    for (const auto& count : seen) CHECK(count.load()==1);
    CHECK(dip_to_px(-4,144)==-6 && scale_rect({0,0,4,4},192).bottom==8);
    auto path = long_path(std::wstring(300,L'a'));
    CHECK(path && path.value().starts_with(LR"(\\?\)"));
    CHECK(!long_path(std::wstring_view(L"x\0y",3)));
    CHECK(!long_path(L"") && !long_path(LR"(\\?\)") && !long_path(LR"(\\?\UNC\)"));
    CHECK(!long_path(LR"(\\?\C:/bad)") && !long_path(LR"(\\.\pipe\x)") && !long_path(L"//./PhysicalDrive0"));
    auto fwd = long_path(L"//?/C:/Windows");
    CHECK(fwd && fwd.value() == LR"(\\?\C:\Windows)");
    CHECK(long_path(LR"(\\host\share\dir)").value()==LR"(\\?\UNC\host\share\dir)");
    auto memory = probe();
    CHECK(memory && memory.value().handles && memory.value().working_set);
    const auto dir = fs::current_path() / ("dump-"+std::to_string(GetCurrentProcessId())+"-"+std::to_string(GetTickCount64()));
    CHECK(fs::create_directory(dir));
    CHECK(CrashCapture::install(dir.wstring()));
    CONTEXT context{};
    RtlCaptureContext(&context);
    EXCEPTION_RECORD record{};
    EXCEPTION_POINTERS fault{&record,&context};
    for (DWORD code : {DWORD(EXCEPTION_STACK_OVERFLOW),0xC0000374ul}) {
        record.ExceptionCode = code;
        CHECK(CrashCapture::capture(&fault)==code);
        CHECK(fs::is_empty(dir));
    }
    EXCEPTION_POINTERS noRecord{nullptr,&context};
    CHECK(CrashCapture::capture(&noRecord)==ERROR_INVALID_PARAMETER && fs::is_empty(dir));
    record.ExceptionCode = EXCEPTION_ACCESS_VIOLATION;
    EXCEPTION_POINTERS noContext{&record,nullptr};
    CHECK(CrashCapture::capture(&noContext)==ERROR_INVALID_PARAMETER && fs::is_empty(dir));
    const DWORD result = CrashCapture::capture();
    std::printf("dump status %lu\n",result);
    CHECK(result==ERROR_SUCCESS);
    bool dump{}, stack{};
    for (const auto& file : fs::directory_iterator(dir)) {
        std::ifstream in(file.path(),std::ios::binary);
        if (file.path().extension()==".dmp") {
            char signature[4]{};
            in.read(signature,4);
            dump = std::string_view(signature,4)=="MDMP";
        } else if (file.path().extension()==".txt") {
            std::string line;
            while (std::getline(in,line)) {
                if (line.find("CrashCapture::capture")!=line.npos || line.find(" main+")!=line.npos) stack=true;
            }
        }
    }
    CHECK(dump && stack);
}
