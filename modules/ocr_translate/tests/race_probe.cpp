// Purpose: Isolate the real model prewarm/recognition path on the synthetic WU02 image.
// Entry: coop_ocr_race_probe image models mode, or --observe image models mode.
// Layer: L4 ocr_translate tests
// Thread: One file-only MTA worker per fresh process, optionally alongside the real prewarmer.
// Ownership: Only caller-supplied synthetic fixture/models. No desktop, network, or clipboard.
// License: GPL-3.0
#include "../src/core.h"
#include "../src/translate.h"
#include "../register.h"
#include <coop/KernelIpc.hpp>
#include <winrt/Windows.Data.Json.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <fstream>
#include "race_observer.h"
#include <objbase.h>
#include <winrt/base.h>
#include <chrono>
#include <cstdio>
#include <thread>

using namespace coop::ocr_translate;
static const char *stateName(PrewarmState s) {
    switch (s) {
    case PrewarmState::Idle: return "Idle";
    case PrewarmState::Running: return "Running";
    case PrewarmState::Ready: return "Ready";
    default: return "FallbackWindows";
    }
}
static void require(bool ok, const char *message) {
    if (!ok) throw std::runtime_error(message);
}
inline bool moduleLauncherCalled = false;
inline void noWindowLauncher(std::wstring_view path) noexcept {
    moduleLauncherCalled = !path.empty();
}
inline void dispatchOcr(coop::CommandBus &bus, std::string_view payload) {
    using namespace coop;
    std::vector<uint8_t> frame(COOP_HEADER_BYTES + payload.size());
    require(EncodeCommand({29, Summon{ToolId::Ocr, payload}}, frame) == frame.size(), "frame_encode");
    uint8_t reply[COOP_HEADER_BYTES]{};
    require(coop_dispatch_frame_v1(&bus, frame.data(), frame.size(), reply, sizeof(reply)) == sizeof(reply)
            && static_cast<Status>(reply[10]) == Status::Ok, "module_dispatch");
}
inline int runModuleProbe(const fs::path &file, const fs::path &models, const std::string &mode) {
    using namespace std::chrono;
    const auto portable = models.parent_path(), data = resolveSharedDataRoot();
    wchar_t self[32768]{};
    const auto size = GetModuleFileNameW(nullptr, self, DWORD(std::size(self)));
    require(size && size < std::size(self) && fs::equivalent(fs::path(self).parent_path(), portable), "probe_staging");
    require((portable.root_name() == L"F:" || portable.root_name() == L"D:" ||
             portable.root_name() == L"f:" || portable.root_name() == L"d:") &&
            fs::equivalent(file.parent_path(), portable / "data") && file.filename() == L"table.png" &&
            data.parent_path() == portable / "data" && data.filename().wstring().starts_with(L"request-") &&
            fs::is_empty(data) && fs::is_regular_file(portable / "portable.flag") &&
            fs::is_regular_file(portable / "data" / "pure_offline.flag") &&
            fs::equivalent(resolveModelsDir(portable, data), models), "isolated_data_root");
    coop::CommandBus bus;
    require(Register(bus) == coop::Status::Ok, "register_ocr");
    SetWorkspaceLauncher(noWindowLauncher);
    struct LauncherExit { ~LauncherExit() { SetWorkspaceLauncher(nullptr); } } launcher;
    const std::string image = winrt::to_string(file.generic_wstring());
    require(image.find_first_of("\"\r\n") == std::string::npos, "fixture_path");
    const auto jobId = "c15probe-" + std::to_string(GetCurrentProcessId());
    const auto json = "{\"id\":\"" + jobId + "\",\"image\":\"" + image +
        "\",\"language\":\"auto\",\"engine\":\"auto\",\"tier\":\"small\"}";
    const auto result = data / "ocr" / "jobs" / ("job-" + jobId) / "result.json";
    const auto start = steady_clock::now();
    dispatchOcr(bus, image); // launchWorkspace -> stubbed launch only -> real triggerPrewarmAsync
    const auto ack = steady_clock::now();
    require(moduleLauncherCalled, "workspace_launcher");
    const bool ready = mode == "module-ready";
    if (ready) require(waitPrewarm(15000).state == PrewarmState::Ready, "ready_timeout");
    else if (mode != "module-immediate") std::this_thread::sleep_until(ack + milliseconds(3));
    const auto before = prewarmSnapshot();
    require(before.state == (ready ? PrewarmState::Ready : PrewarmState::Running)
            && fs::equivalent(before.modelsDir, models), "prewarm_or_models");
    const auto submit = steady_clock::now();
    std::printf("phase=module_begin prewarm=%s ack_to_submit_ms=%.3f launch_to_submit_ms=%.3f\n",
                stateName(before.state), duration<double,std::milli>(submit-ack).count(),
                duration<double,std::milli>(submit-start).count());
    std::fflush(stdout);
    dispatchOcr(bus, json); // real OnSummon/parse/worker/execute/Apartment/recognize/commit
    const auto deadline = submit + seconds(45);
    while (!fs::exists(result) && steady_clock::now() < deadline)
        std::this_thread::sleep_for(milliseconds(5));
    require(fs::is_regular_file(result) && fs::file_size(result) < 2*1024*1024, "result_not_committed");
    std::ifstream input(result, std::ios::binary);
    const std::string bytes((std::istreambuf_iterator<char>(input)), {});
    const auto obj = winrt::Windows::Data::Json::JsonObject::Parse(winrt::to_hstring(bytes));
    const auto backend = winrt::to_string(obj.GetNamedString(L"backend", L"missing"));
    const auto blocks = obj.HasKey(L"blocks") ? obj.GetNamedArray(L"blocks").Size() : 0;
    auto text = winrt::to_string(obj.GetNamedString(L"text", L""));
    for (auto &c : text) if (c >= 'a' && c <= 'z') c = char(c-'a'+'A');
    bool token = false;
    for (auto w : {"ALPHA","DELTA","MODEL","OMEGA","238"}) token |= text.find(w) != text.npos;
    const auto after = waitPrewarm(15000);
    const bool fallback = !obj.GetNamedString(L"fallback", L"missing").empty();
    std::printf("phase=module_end backend=%s fallback_count=%d blocks=%u fixture_match=%d "
                "elapsed_ms=%.3f prewarm=%s prewarm_backend=%s result_status=%s\n",
                backend.c_str(), int(fallback), blocks, int(token),
                duration<double,std::milli>(steady_clock::now()-submit).count(), stateName(after.state),
                after.backend.c_str(), winrt::to_string(obj.GetNamedString(L"status",L"missing")).c_str());
    require(obj.GetNamedString(L"status",L"") == L"ok" && backend == "directml" && !fallback && blocks > 0 &&
            token && after.state == PrewarmState::Ready && after.backend == "directml", "module_result");
    require(bus.Unregister(coop::ToolId::Ocr) == coop::Status::Ok, "module_join");
    std::printf("phase=finished status=0\n");
    return 0;
}
static int run(const fs::path &file, const fs::path &models, std::string mode) {
    if (mode == "module-concurrent" || mode == "module-ready" || mode == "module-immediate")
        return runModuleProbe(file, models, mode);
    const bool concurrent = mode == "concurrent", ready = mode == "ready";
    const bool warm = concurrent || ready;
    require(warm || mode == "cpu" || mode == "directml" || mode == "windows", "mode");
    int status = 30;
    // Start prewarm on the launcher, just as the workspace entry point does.
    if (warm) startPrewarm(models, true);
    std::jthread worker([&] {
        try {
            winrt::init_apartment(winrt::apartment_type::multi_threaded);
            struct ApartmentExit { ~ApartmentExit() { winrt::uninit_apartment(); } } apartment;
            const auto image = loadImage(file);
            Options options{models};
            options.engine = warm ? "auto" : mode;
            const auto before = ready ? waitPrewarm(15000) : prewarmSnapshot();
            std::printf("phase=recognize_begin worker_tid=%lu prewarm=%s\n", GetCurrentThreadId(), stateName(before.state));
            std::fflush(stdout);
            require(before.state == (ready ? PrewarmState::Ready : concurrent ? PrewarmState::Running : PrewarmState::Idle), "precondition");
            const auto start = std::chrono::steady_clock::now();
            auto page = recognize(image, options);
            const auto ms = std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now() - start).count();
            // Match WU02's actual fixture acceptance; do not emit recognized content.
            bool token = false;
            for (const auto &b : page.blocks) {
                auto upper = b.text;
                for (auto &c : upper) if (c >= 'a' && c <= 'z') c = char(c-'a'+'A');
                for (auto word : {"ALPHA","DELTA","MODEL","OMEGA","238"})
                    token |= upper.find(word) != std::string::npos;
            }
            auto after = warm ? waitPrewarm(15000) : prewarmSnapshot();
            std::printf("phase=recognize_end backend=%s fallback_count=%d blocks=%zu fixture_match=%d elapsed_ms=%.3f prewarm=%s prewarm_backend=%s\n",
                page.backend.c_str(), !page.fallback.empty(), page.blocks.size(), int(token), ms, stateName(after.state), after.backend.c_str());
            std::fflush(stdout);
            require(token && !page.blocks.empty(), "fixture_result");
            require(warm ? after.state == PrewarmState::Ready && page.backend == "directml" && after.backend == "directml" :
                           page.backend == mode, "actual_backend");
            require(page.fallback.empty(), "unexpected_fallback");
            status = 0;
        } catch (const winrt::hresult_error &e) {
            std::printf("error=hresult code=0x%08x\n", static_cast<unsigned>(e.code().value));
        } catch (const std::exception &e) {
            std::printf("error=%s\n", e.what());
        }
    });
    worker.join();
    releasePrewarm();
    std::printf("phase=finished status=%d\n", status);
    return status;
}
int wmain(int argc, wchar_t **argv) {
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
    if (!SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32)) return 32;
    if (argc == 5 && std::wstring_view(argv[1]) == L"--observe") return observeProbe(argc, argv);
    if (argc != 4) return 2;
    try {
        winrt::check_hresult(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE));
        struct ApartmentExit { ~ApartmentExit() { CoUninitialize(); } } apartment;
        return run(argv[1], argv[2], winrt::to_string(argv[3]));
    } catch (const winrt::hresult_error &e) {
        std::printf("error=hresult code=0x%08x\n", static_cast<unsigned>(e.code().value));
        return 31;
    } catch (const std::exception &e) {
        std::printf("error=%s\n", e.what());
        return 31;
    } catch (...) {
        return 31;
    }
}
