// Purpose: Portable synthetic screenshots and assertions
// Entry: wmain
// Layer: L4 ocr_translate
// Thread: Test MTA
// Ownership: request-scoped values and RAII resources
// License: GPL-3.0
#include "http_cancel.h"
#include "model_init_gate_tests.h"
#include "../src/table.h"
#include "../src/clipboard.h"
#include "../src/translate.h"
#include "../register.h"
#include <coop/KernelIpc.hpp>
#include <atomic>
#include <chrono>
#include <future>
#include <mutex>
#include <sstream>
#include <thread>
#include <windows.h>
#include <dwmapi.h>
#include <winrt/base.h>
#include <fstream>
#include <iostream>
using namespace coop::ocr_translate;
#ifdef COOP_TEST_REAL_PIN
// The top-level integration target supplies the optional UI assertions.
namespace ocr_test {
void registerPin(coop::CommandBus &bus);
void verifyPin(coop::CommandBus &bus);
}
#endif
static void require(bool value, const char *detail) {
    if (!value)
        throw std::runtime_error(detail);
}
static Image fixture(const wchar_t *sample = nullptr, const wchar_t *face = L"Arial") {
    Image image{640, 240, std::vector<uint8_t>(640 * 240 * 4, 255)};
    BITMAPINFO info{};
    info.bmiHeader = {sizeof(BITMAPINFOHEADER), 640, -240, 1, 32, BI_RGB, 0, 0, 0, 0, 0};
    auto dc = CreateCompatibleDC(nullptr);
    void *buffer = nullptr;
    auto bmp = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &buffer, nullptr, 0);
    auto font = CreateFontW(-48, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                            CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, 0, face);
    require(dc && bmp && font && buffer, "GDI");
    auto old = SelectObject(dc, bmp), oldFont = SelectObject(dc, font);
    std::memset(buffer, 255, image.bgra.size());
    if (sample) {
        RECT area{30, 30, 610, 210};
        DrawTextW(dc, sample, -1, &area, DT_SINGLELINE | DT_CENTER | DT_VCENTER | DT_NOPREFIX);
    } else {
        TextOutW(dc, 50, 40, L"HELLO", 5);
        TextOutW(dc, 410, 40, L"12345", 5);
        TextOutW(dc, 50, 140, L"WORLD", 5);
        TextOutW(dc, 410, 140, L"67890", 5);
    }
    GdiFlush();
    std::memcpy(image.bgra.data(), buffer, image.bgra.size());
    for (size_t i = 3; i < image.bgra.size(); i += 4)
        image.bgra[i] = 255;
    SelectObject(dc, oldFont);
    SelectObject(dc, old);
    DeleteObject(bmp);
    DeleteObject(font);
    DeleteDC(dc);
    return image;
}

static void providers() {
    Plan plan;
    plan.engines = {"google", "deepl", "glossary"};
    plan.glossary = {{"HELLO", "你好"}};
    std::atomic<int> calls{};
    std::promise<void> arrived;
    auto both = arrived.get_future().share();
    Transport fake = [&](auto &engine, auto &path, auto &body) -> std::string {
        if (++calls == 2)
            arrived.set_value();
        require(both.wait_for(std::chrono::seconds(4)) == std::future_status::ready, "sequential");
        if (engine == "google") {
            require(path.ends_with("q=HELLO") && body.empty(), "google request");
            return R"([[["您好","HELLO"]]])";
        }
        require(path == "/v2/translate" && body.find("ZH-HANS") != body.npos, "deepl request");
        return R"({"translations":[{"text":"哈喽"}]})";
    };
    auto offline = compare({"HELLO"}, plan, fake);
    require(!calls && offline[0].error == "offline" && offline[1].error == "offline" &&
                offline[2].lines == Lines{"你好"},
            "offline network guard");
    plan.online = true;
    auto result = compare({"HELLO"}, plan, fake);
    require(calls == 2 && result[0].lines == Lines{"您好"} && result[1].lines == Lines{"哈喽"},
            "parallel translation");
    result = compare({"HELLO"}, plan, [](auto &engine, auto &, auto &) -> std::string {
        if (engine == "google")
            throw std::runtime_error("disconnected");
        return "invalid";
    });
    require(result[0].error == "disconnected" && !result[1].error.empty() && result[2].lines == Lines{"你好"},
            "isolation");
    // Multi-line Google batch with a leading blank line must preserve line correspondence.
    Plan multi;
    multi.engines = {"google"};
    multi.online = true;
    auto blankLead = compare({"", "HELLO"}, multi, [](auto &, auto &path, auto &) -> std::string {
        require(path.find("q=%0AHELLO") != path.npos, "google leading blank newline preserved");
        return R"([[["x\n",""],["你好","HELLO"]]])";
    });
    require(blankLead.size() == 1 && blankLead[0].error.empty() && blankLead[0].lines == Lines{"x", "你好"},
            "google blank leading line");
    std::cout << "parallel providers, disconnect and offline guard passed\n";
}
static void waveProviders() {
    Plan plan;
    plan.engines = {"google", "deepl", "openai", "index_translate"};
    plan.online = true;
    plan.endpoint = "https://test.invalid/custom/v1";
    plan.model = "fixture-1";
    std::atomic<int> hits{};
    std::promise<void> arrived;
    auto all = arrived.get_future().share();
    Transport mock = [&](auto &engine, auto &path, auto &body) -> std::string {
        if (++hits == 4) arrived.set_value();
        require(all.wait_for(std::chrono::seconds(4)) == std::future_status::ready, "four concurrent");
        if (engine == "google") return R"([[["一","HELLO"]]])";
        if (engine == "deepl") return R"({"translations":[{"text":"二"}]})";
        if (engine == "openai")
            require(path == "/custom/v1/chat/completions" && body.find("fixture-1") != body.npos, "custom endpoint");
        else
            require(engine == "index_translate" && body.find("Index-Translate-9B") != body.npos, "web request");
        return R"({"choices":[{"message":{"content":"译文"}}]})";
    };
    auto out = compare({"HELLO"}, plan, mock);
    require(hits == 4 && out[0].lines == Lines{"一"} && out[1].lines == Lines{"二"} &&
            out[2].lines == Lines{"译文"} && out[3].lines == Lines{"译文"}, "four engines");
    plan.engines.push_back("glossary");
    bool refused = false;
    try { (void)compare({"x"}, plan, mock); } catch (const std::invalid_argument &) { refused = true; }
    require(refused && hits == 4, "fifth route rejected");
    plan.engines.pop_back();
    fs::create_directories("data");
    std::ofstream("data/settings.json") << "{";
    out = compare({"HELLO"}, plan, mock);
    fs::remove("data/settings.json");
    require(hits == 4 && std::ranges::all_of(out, [](auto &v) { return v.error == "offline"; }),
            "malformed settings fail closed");
    plan.engines = {"web"};
    auto fallback = compare({"HELLO"}, plan, [&](auto &engine, auto &path, auto &body) -> std::string {
        if (engine == "google") throw std::runtime_error("rate_limited");
        return mock(engine, path, body);
    });
    require(hits == 5 && fallback[0].lines == Lines{"译文"}, "keyless fallback");
    auto locked = compare({"HELLO"}, plan, [&](auto &, auto &, auto &) -> std::string {
        ++hits;
        std::ofstream("data/pure_offline.flag") << "1";
        throw std::runtime_error("rate_limited");
    });
    fs::remove("data/pure_offline.flag");
    require(hits == 6 && locked[0].error == "offline", "lock between web attempts");
    // Fail closed on non-boolean offline values, non-object sections, empty env var, and COOP_DATA_ROOT lock.
    for (const char *badCfg : {R"({"pure_offline":"false"})", R"({"offline":0})",
                               R"({"privacy":null})", R"({"general":123})"}) {
        std::ofstream("data/settings.json") << badCfg;
        out = compare({"HELLO"}, plan, mock);
        fs::remove("data/settings.json");
        require(hits == 6 && out[0].error == "offline", "ambiguous settings fail closed");
    }
    require(SetEnvironmentVariableW(L"COOP_OFFLINE", L"") != FALSE, "set empty COOP_OFFLINE");
    out = compare({"HELLO"}, plan, mock);
    SetEnvironmentVariableW(L"COOP_OFFLINE", nullptr);
    require(hits == 6 && out[0].error == "offline", "empty COOP_OFFLINE fails closed");
    const auto envLockedRoot = fs::absolute("env_locked_root");
    fs::create_directories(envLockedRoot);
    std::ofstream(envLockedRoot / "pure_offline.flag") << "1";
    require(SetEnvironmentVariableW(L"COOP_DATA_ROOT", envLockedRoot.c_str()) != FALSE, "set COOP_DATA_ROOT");
    Plan explicitPlan = plan;
    explicitPlan.dataRoot = fs::absolute("data");
    out = compare({"HELLO"}, explicitPlan, mock);
    SetEnvironmentVariableW(L"COOP_DATA_ROOT", nullptr);
    fs::remove_all(envLockedRoot);
    require(hits == 6 && out[0].error == "offline", "COOP_DATA_ROOT offline lock overrides explicit dataRoot");
    std::cout << "4 parallel adapters, web fallback and mid-flight offline lock passed\n";
}
static void openAIEndpointTests() {
    const std::string overlongLabel = "https://" + std::string(64, 'a') + ".example.com/v1";
    const std::vector<std::string> rejected = {
        "https://localhost/v1",
        "https://LOCALHOST/v1",
        "https://sub.localhost/v1",
        "https://SUB.LOCALHOST/v1",
        "https://LOCALHOST./v1",
        "https://.api.openai.com/v1",
        "https://api..openai.com/v1",
        "https://api.openai.com./v1",
        "https://-api.openai.com/v1",
        "https://api-.openai.com/v1",
        overlongLabel,
        "https://intranet/v1",
        "https://127.0.0.1/v1",
        "https://127.1/v1",
        "https://2130706433/v1",
        "https://0177.0.0.1/v1",
        "https://0x7f.1/v1",
        "https://0x7f000001/v1",
        "https://0.0.0.0/v1",
        "https://169.254.169.254/v1",
        "https://224.0.0.1/v1",
        "https://255.255.255.255/v1",
        "https://[::1]/v1",
        "https://[fe80::1]/v1",
        "https://api.openai.com//v1",
        "https://api.openai.com/./v1",
        "https://api.openai.com/v1/.",
        "https://api.openai.com/v1/../v2",
    };
    for (const auto &endpoint : rejected) {
        Plan bad;
        bad.endpoint = endpoint;
        bad.model = "fixture-1";
        bool threw = false;
        try {
            validateOpenAI(bad);
        } catch (const std::invalid_argument &) {
            threw = true;
        }
        require(threw, endpoint.c_str());
    }
    Plan upper;
    upper.engines = {"openai"};
    upper.online = true;
    upper.endpoint = "https://TEST.INVALID/custom/v1";
    upper.model = "fixture-1";
    validateOpenAI(upper);
    std::string seenPath;
    auto upperOut = compare({"HELLO"}, upper, [&](auto &engine, auto &path, auto &) -> std::string {
        require(engine == "openai", "openai upper engine");
        seenPath = path;
        return R"({"choices":[{"message":{"content":"译文"}}]})";
    });
    require(seenPath == "/custom/v1/chat/completions" && upperOut.size() == 1 &&
                upperOut[0].lines == Lines{"译文"},
            "uppercase endpoint normalized");
    for (const char *rootUrl :
         {"https://API.OPENAI.COM", "https://API.OPENAI.COM/", "https://API.OPENAI.COM/v1/"}) {
        Plan rootPlan = upper;
        rootPlan.endpoint = rootUrl;
        validateOpenAI(rootPlan);
        seenPath.clear();
        auto rootOut = compare({"HELLO"}, rootPlan, [&](auto &, auto &path, auto &) -> std::string {
            seenPath = path;
            return R"({"choices":[{"message":{"content":"译文"}}]})";
        });
        require(seenPath == "/v1/chat/completions" && rootOut.size() == 1 &&
                    rootOut[0].lines == Lines{"译文"},
                "root endpoint normalized");
    }
    std::cout << "OpenAI endpoint SSRF, hostname and path boundary tests passed\n";
}
static std::string read(const fs::path &p) {
    std::ifstream f(p, std::ios::binary);
    require(f.good(), "missing result");
    return std::string(std::istreambuf_iterator<char>(f), {});
}
static void busTests() {
    using namespace coop;
    // Match the screenshot writer's sharing contract throughout OCR, rescan
    // and image translation. The fixture itself remains caller-owned.
    winrt::handle writer(CreateFileW(L"test.png", GENERIC_WRITE | DELETE, FILE_SHARE_READ,
                                     nullptr, OPEN_EXISTING, 0, nullptr));
    winrt::handle view(CreateFileW(L"test.png", GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr));
    OVERLAPPED range{};
    require(writer && view && LockFileEx(view.get(), LOCKFILE_FAIL_IMMEDIATELY, 0, MAXDWORD,
                                        MAXDWORD, &range), "screenshot lease");
    require(loadImage("test.png").bgra == fixture().bgra, "leased preview");
    CommandBus bus;
    require(Register(bus) == Status::Ok && Register(bus) == Status::AlreadyRegistered, "register");
    auto id = std::to_string(GetTickCount64()) + "-" + std::to_string(GetCurrentProcessId());
    auto send = [&](ToolId tool, std::string payload) {
        std::vector<uint8_t> frame(COOP_HEADER_BYTES + payload.size());
        require(EncodeCommand({17, Summon{tool, payload}}, frame) == frame.size(), "frame");
        uint8_t reply[COOP_HEADER_BYTES]{};
        require(coop_dispatch_frame_v1(&bus, frame.data(), frame.size(), reply, sizeof(reply)) == sizeof(reply),
                "ACK");
        require(reply[12] == 17, "sequence");
        return static_cast<Status>(reply[10]);
    };
    require(send(ToolId::Ocr, R"({"id":"../x","image":"bad"})") == Status::InvalidArgument, "invalid job");
    const auto file = winrt::to_string(fs::absolute("test.png").generic_wstring());
    auto payload = [&](std::string tag, std::string args) {
        return "{\"id\":\"" + id + tag + "\",\"image\":\"" + file + "\"," + args + "}";
    };
    auto folder = [&](std::string tag) { return fs::path("data/ocr/jobs") / ("job-" + id + tag); };
    auto wait = [&](std::string tag) {
        auto path = folder(tag) / "result.json";
        for (int i = 0; i < 1200 && !fs::exists(path); ++i)
            Sleep(50);
        auto s = read(path);
        std::cout << "job " << tag << " " << s.substr(0, 140) << std::endl;
        return s;
    };
    const auto csv = fs::absolute(id + ".csv");
    auto request = payload("ocr", R"("engine":"auto","exportCsv":")" +
                           winrt::to_string(csv.generic_wstring()) + "\"");
    require(send(ToolId::Ocr, request) == Status::Ok, "OCR submit");
    auto result = wait("ocr");
    require(result.find("windows") != result.npos && result.find("model_missing") != result.npos,
            "model fallback");
    require(result.find(R"(HELLO\t12345\nWORLD\t67890)") != result.npos, "row-major plaintext");
    require(read(csv) == "\xEF\xBB\xBFHELLO,12345\r\nWORLD,67890", "explicit CSV BOM and CRLF");
    require(read(folder("ocr") / "table.csv").find("HELLO,12345") != result.npos &&
                read(folder("ocr") / "table.md").find("| WORLD | 67890 |") != result.npos,
            "export");
    require(send(ToolId::Ocr, request) == Status::InvalidArgument, "duplicate job");
    require(send(ToolId::Ocr, payload("lang", R"("engine":"windows","language":"zz-ZZ")")) == Status::Ok,
            "lang");
    require(wait("lang").find("ms-settings:regionlanguage") != result.npos, "language guidance");
#ifdef COOP_TEST_REAL_PIN
    ocr_test::registerPin(bus);
#endif
    require(send(ToolId::Translate, payload("paint", R"("engine":"windows","x":37,"y":53,"glossary":{"HELLO":"你好"})")) ==
                Status::Ok,
            "paint");
    require(wait("paint").find("translated.png") != result.npos, "overlay job");
    require(loadImage(folder("paint") / "translated.png").bgra != fixture().bgra, "job output");
#ifdef COOP_TEST_REAL_PIN
    ocr_test::verifyPin(bus);
#endif
    require(send(ToolId::Translate,
                 "{\"id\":\"" + id + R"(offline","text":"demo","engines":["google","deepl"]})") == Status::Ok,
            "text");
    require(wait("offline").find("offline") != result.npos, "offline result");
    require(bus.Dispatch(PowerStateChange{PowerState::Suspend}) == Status::Ok, "suspend");
    require(bus.Unregister(ToolId::Ocr) == Status::Ok && Register(bus) == Status::AlreadyRegistered &&
                !bus.Contains(ToolId::Ocr) && bus.Contains(ToolId::Translate),
            "rollback");
}

static std::mutex g_launchMutex;
static std::vector<std::wstring> g_launchedPaths;
static void testWorkspaceLauncher(std::wstring_view path) noexcept {
    try {
        std::lock_guard lock(g_launchMutex);
        g_launchedPaths.emplace_back(path);
    } catch (...) {
    }
}
static std::atomic<int> g_consentCalls{};
static std::atomic<bool> g_consentAllow{false};
static bool testConsentPrompt(std::wstring_view, std::wstring_view, std::wstring_view) noexcept {
    ++g_consentCalls;
    return g_consentAllow.load();
}

static void screenTests(coop::CommandBus &bus) {
    using namespace coop;
    // Only expose our own synthetic image to the capture path.
    auto image = fixture();
    auto w = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW, L"STATIC", L"", WS_POPUP,
                             20, 30, 640, 240, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    require(w != nullptr, "screen fixture window");
    ShowWindow(w, SW_SHOWNOACTIVATE);
    UpdateWindow(w);
    HDC dc = GetDC(w);
    BITMAPINFO info{};
    info.bmiHeader = {sizeof(BITMAPINFOHEADER), 640, -240, 1, 32, BI_RGB, 0, 0, 0, 0, 0};
    require(SetDIBitsToDevice(dc, 0, 0, 640, 240, 0, 0, 0, 240, image.bgra.data(), &info,
                              DIB_RGB_COLORS) != 0, "draw screen fixture");
    ReleaseDC(w, dc);
    GdiFlush();
    DwmFlush();
    auto id = "region-" + std::to_string(GetTickCount64());
    auto json = "{\"id\":\"" + id +
        R"(","region":{"x":20,"y":30,"width":640,"height":240},"engine":"windows"})";
    require(bus.Dispatch(Summon{ToolId::Ocr, json}) == Status::Ok, "screen rectangle submit");
    const auto result = fs::path("data/ocr/jobs") / ("job-" + id) / "result.json";
    for (int i = 0; i < 500 && !fs::exists(result); ++i) Sleep(20);
    auto text = read(result);
    require(text.find("HELLO") != text.npos && text.find("67890") != text.npos, "screen OCR result");
    g_launchedPaths.clear();
    require(bus.Dispatch(Summon{ToolId::Ocr, "show"}) == Status::Ok, "show picker");
    auto picker = FindWindowW(L"CoopTools.Ocr.Selection", L"OCR");
    require(picker && GetWindowThreadProcessId(picker, nullptr) == GetCurrentThreadId(), "local picker");
    POINT a{20, 30}, b{660, 270};
    ScreenToClient(picker, &a);
    ScreenToClient(picker, &b);
    SendMessageW(picker, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(b.x,b.y));
    SendMessageW(picker, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(a.x,a.y));
    SendMessageW(picker, WM_LBUTTONUP, 0, MAKELPARAM(a.x,a.y));
    for (int i = 0; i < 500 && g_launchedPaths.empty(); ++i) {
        MSG msg{};
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&msg);
        Sleep(10);
    }
    DestroyWindow(w);
    require(g_launchedPaths.size() == 1, "picker launched workspace");
    auto shot = loadImage(g_launchedPaths[0]);
    require(shot.width == 640 && shot.height == 240 && nonBlackFrame(shot), "leased region PNG");
    std::cout << "screen OCR, reverse drag and leased PNG passed\n";
}

static void workspaceAndPrewarmTests(const fs::path &modelsDir) {
    using namespace coop;
    CommandBus bus;
    SetWorkspaceLauncher(nullptr);
    require(Register(bus) == Status::Ok, "nu03 register");
    auto send = [&](ToolId tool, std::string payload) {
        std::vector<uint8_t> frame(COOP_HEADER_BYTES + payload.size());
        require(EncodeCommand({29, Summon{tool, payload}}, frame) == frame.size(), "nu03 frame");
        uint8_t reply[COOP_HEADER_BYTES]{};
        require(coop_dispatch_frame_v1(&bus, frame.data(), frame.size(), reply, sizeof(reply)) == sizeof(reply),
                "nu03 ACK");
        return static_cast<Status>(reply[10]);
    };

    // Without launcher installed, interactive 12 fails cleanly without MessageBox or file dialog.
    require(send(ToolId::Ocr, "") == Status::Failed, "no launcher empty");
    require(send(ToolId::Ocr, "show") == Status::Failed, "no launcher show");
    require(send(ToolId::Translate, "show") == Status::Unsupported, "translate interactive disabled");

    // Empty and show select a rectangle. Dismissing must not open a file picker.
    g_launchedPaths.clear();
    SetWorkspaceLauncher(&testWorkspaceLauncher);
    auto t0 = std::chrono::steady_clock::now();
    require(send(ToolId::Ocr, "") == Status::Ok, "bridge empty");
    auto dtMs = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    require(dtMs < 1000, "region picker non-blocking");
    require(bus.Dispatch(Dismiss{ToolId::Ocr}) == Status::Ok, "cancel empty");
    require(send(ToolId::Ocr, "show") == Status::Ok, "bridge show");
    require(bus.Dispatch(Dismiss{ToolId::Ocr}) == Status::Ok, "cancel show");
    require(send(ToolId::Ocr, "region") == Status::Ok, "region command");
    require(bus.Dispatch(Dismiss{ToolId::Ocr}) == Status::Ok, "cancel region");
    require(send(ToolId::Ocr, "workspace") == Status::Ok, "explicit workspace");
    const auto absImg = fs::absolute("test.png");
    const auto utf8Img = winrt::to_string(absImg.generic_wstring());
    require(send(ToolId::Ocr, utf8Img) == Status::Ok, "bridge image path");
    require(send(ToolId::Ocr, "../relative.png") == Status::InvalidArgument, "reject relative path");
    require(send(ToolId::Ocr, R"(\\server\share\a.png)") == Status::InvalidArgument, "reject UNC path");
    require(send(ToolId::Ocr, "warmup") == Status::Ok, "warmup ack");
    {
        std::lock_guard lock(g_launchMutex);
        require(g_launchedPaths.size() == 2 && g_launchedPaths[0].empty() &&
                    g_launchedPaths[1] == absImg.generic_wstring(),
                "launched paths mismatch");
    }
    screenTests(bus);
    SetWorkspaceLauncher(nullptr);

    // Blank image should cleanly emit no_text without MessageBox.
    Image blank{320, 120, std::vector<uint8_t>(320 * 120 * 4, 255)};
    saveImage("blank.png", blank);
    auto id = "nu03-" + std::to_string(GetTickCount64());
    auto blankPath = winrt::to_string(fs::absolute("blank.png").generic_wstring());
    auto blankPayload = "{\"id\":\"" + id + "blank\",\"image\":\"" + blankPath + "\",\"engine\":\"windows\"}";
    require(send(ToolId::Ocr, blankPayload) == Status::Ok, "blank submit");
    auto blankResPath = fs::path("data/ocr/jobs") / ("job-" + id + "blank") / "result.json";
    for (int i = 0; i < 600 && !fs::exists(blankResPath); ++i)
        Sleep(25);
    auto blankJson = read(blankResPath);
    require(blankJson.find("no_text") != blankJson.npos, "blank no_text json");

    // Outbound consent default-cancel + pure_offline fail-closed.
    g_consentCalls = 0;
    g_consentAllow = false;
    setConsentPromptForTest(&testConsentPrompt);
    require(send(ToolId::Translate, "{\"id\":\"" + id +
                                        R"(deny","text":"HELLO","engines":["google"],"online":true})") ==
                Status::Failed,
            "consent cancel blocks job");
    require(g_consentCalls == 1 && !fs::exists(fs::path("data/ocr/jobs") / ("job-" + id + "deny")),
            "denied job must not start");
    fs::create_directories("data");
    std::ofstream("data/pure_offline.flag") << "1\n";
    g_consentAllow = true;
    require(send(ToolId::Translate, "{\"id\":\"" + id +
                                        R"(locked","text":"HELLO","engines":["google"],"online":true})") ==
                Status::Ok,
            "offline locked degrades online");
    require(g_consentCalls == 1, "offline lock skips outbound consent");
    auto lockedRes = fs::path("data/ocr/jobs") / ("job-" + id + "locked") / "result.json";
    for (int i = 0; i < 400 && !fs::exists(lockedRes); ++i)
        Sleep(25);
    require(read(lockedRes).find("offline") != std::string::npos, "offline lock enforces local only");
    fs::remove("data/pure_offline.flag");
    setConsentPromptForTest(nullptr);

    // Model dir priority & true async prewarm (missing -> FallbackWindows, valid -> Ready).
    const fs::path probeRoot = fs::absolute("probe_dirs");
    fs::remove_all(probeRoot);
    wchar_t previous[32768]{};
    auto count = GetEnvironmentVariableW(L"APPDATA", previous, 32768);
    SetEnvironmentVariableW(L"APPDATA", probeRoot.c_str());
    const auto external = probeRoot / "CoopTools" / "models" / "ocr";
    fs::create_directories(external);
    std::ofstream(external / "PP-OCRv6_det_small.onnx") << "x";
    require(resolveModelsDir(probeRoot / "exe", probeRoot / "data") == external, "APPDATA external OCR");
    SetEnvironmentVariableW(L"APPDATA", count ? previous : nullptr);
    fs::remove_all(probeRoot);
    fs::create_directories(probeRoot / "exe" / "ocr-models");
    fs::create_directories(probeRoot / "data" / "ocr" / "models");
    std::ofstream(probeRoot / "data" / "ocr" / "models" / "PP-OCRv6_det_small.onnx") << "x";
    require(resolveModelsDir(probeRoot / "exe", probeRoot / "data") ==
                probeRoot / "data" / "ocr" / "models",
            "fallback to data/ocr/models");
    std::ofstream(probeRoot / "exe" / "ocr-models" / "PP-OCRv6_det_small.onnx") << "x";
    require(resolveModelsDir(probeRoot / "exe", probeRoot / "data") == probeRoot / "exe" / "ocr-models",
            "prefer ocr-models");
    fs::create_directories(probeRoot / "exe" / "models");
    std::ofstream(probeRoot / "exe" / "models" / "PP-OCRv6_det_small.onnx") << "x";
    require(resolveModelsDir(probeRoot / "exe", probeRoot / "data") == probeRoot / "exe" / "models",
            "prefer models/");
    fs::remove_all(probeRoot);

    releasePrewarm();
    startPrewarm(fs::absolute("nonexistent_models_dir"), true);
    auto missSnap = waitPrewarm(5000);
    require(missSnap.state == PrewarmState::FallbackWindows && missSnap.backend == "windows",
            "missing models fallback windows");
    if (!modelsDir.empty() && fs::exists(modelsDir / "PP-OCRv6_det_small.onnx")) {
        auto p0 = std::chrono::steady_clock::now();
        startPrewarm(modelsDir, true);
        auto callMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                          std::chrono::steady_clock::now() - p0)
                          .count();
        require(callMs < 50, "startPrewarm returns asynchronously");
        auto readySnap = waitPrewarm(20000);
        require(readySnap.state == PrewarmState::Ready &&
                    (readySnap.backend == "directml" || readySnap.backend == "cpu"),
                "async prewarm ready");
        std::cout << "async prewarm ready via " << readySnap.backend << "\n";
    }
    releasePrewarm();
    require(prewarmSnapshot().state == PrewarmState::Idle, "releasePrewarm idle");
    // Concurrent startPrewarm/releasePrewarm must neither deadlock nor leave stale worker running.
    {
        const fs::path dummyA = fs::absolute("prewarm_race_a");
        const fs::path dummyB = fs::absolute("prewarm_race_b");
        fs::create_directories(dummyA);
        fs::create_directories(dummyB);
        std::ofstream(dummyA / "PP-OCRv6_det_small.onnx", std::ios::binary) << std::string(1024, 'A');
        std::ofstream(dummyA / "PP-OCRv6_rec_small.onnx", std::ios::binary) << std::string(1024, 'A');
        std::ofstream(dummyB / "PP-OCRv6_det_small.onnx", std::ios::binary) << std::string(1024, 'B');
        std::ofstream(dummyB / "PP-OCRv6_rec_small.onnx", std::ios::binary) << std::string(1024, 'B');
        std::atomic<bool> finished{false};
        std::thread racer([&] {
            for (int i = 0; i < 12; ++i) {
                std::thread t1([&] { startPrewarm(dummyA, false); });
                std::thread t2([&] { startPrewarm(dummyB, false); });
                t1.join();
                t2.join();
                releasePrewarm();
            }
            finished = true;
        });
        for (int i = 0; i < 200 && !finished.load(); ++i)
            Sleep(25);
        require(finished.load(), "prewarm concurrent start/release deadlock");
        racer.join();
        require(prewarmSnapshot().state == PrewarmState::Idle, "prewarm stays idle after release");
        fs::remove_all(dummyA);
        fs::remove_all(dummyB);
    }
    std::cout << "NU03 workspace bridge, blank no_text, consent/offline lock & async prewarm passed\n";
}
static void csvFormulaProtection() {
    const OcrTableGrid grid{true, 2, 5, {
        {"=SUM(1,2)", "+cmd", "-cmd", "@cmd", "-3.14"},
        {" \t=1", "\xef\xbb\xbf@cmd", "+2.5e-3", "-3+4", "=A1&\"x\""}
    }};
    const std::string expected = "\"'=SUM(1,2)\",'+cmd,'-cmd,'@cmd,-3.14\r\n"
                                 "' \t=1,'\xef\xbb\xbf@cmd,+2.5e-3,'-3+4,\"'=A1&\"\"x\"\"\"";
    require(grid.toCsv(false) == expected && grid.toCsv() == "\xef\xbb\xbf" + expected,
            "CSV neutralizes formulas inside field quotes and preserves signed numbers");
    require(grid.cells[0][0] == "=SUM(1,2)", "CSV protection leaves OCR cells intact");
}

static void narrowTranslation() {
    // All-white input at the bottom right prevents expansion and makes erasure alone invisible.
    const Image page{84, 32, std::vector<uint8_t>(84 * 32 * 4, 255)};
    const Rect box{36, 16, 48, 16};
    const auto output = paint(page, {{"Label", box}}, {std::string(600, 'H')}, "en");
    require(output.width == page.width && output.height == page.height && output.bgra.size() == page.bgra.size(),
            "narrow overlay dimensions");
    int inkRows = 0, inkPixels = 0;
    for (int y = 0; y < page.height; ++y) {
        int row = 0;
        for (int x = 0; x < page.width; ++x) {
            const auto *pixel = output.pixel(x, y);
            require(pixel[3] == 255, "overlay preserves opacity");
            if (x < box.x || y < box.y)
                require(!std::memcmp(pixel, page.pixel(x, y), 4), "narrow overlay stays in bounds");
            else if (pixel[0] < 160 && pixel[1] < 160 && pixel[2] < 160)
                ++row;
        }
        if (row >= 2) ++inkRows;
        inkPixels += row;
    }
    require(inkRows >= 4 && inkPixels >= 16 && inkPixels < box.width * box.height / 2,
            "long translation renders multi-pixel glyphs, not a dot or solid plate");

    const Lines input{"Label", "const auto n = f();", "https://example.invalid/a?q=1"};
    Plan plan;
    plan.engines = {"google"};
    plan.overlay = plan.online = true;
    int calls = 0;
    auto result = compare(input, plan, [&](auto &, auto &path, auto &) -> std::string {
        ++calls;
        require(path.ends_with("q=Label"), "only human-readable text sent");
        return R"([[["Translated","Label"]]])";
    });
    require(calls == 1 && result.size() == 1 && result[0].error.empty() &&
            result[0].lines == Lines{"Translated", input[1], input[2]}, "protected spans bypass translation");
    const auto source = fixture();
    const std::vector<OcrResult> blocks{
        {input[0], {10, 40, 60, 45}}, {input[1], {60, 40, 250, 45}}, {input[2], {40, 120, 480, 70}}
    };
    // Deliberately supply replacements even for protected blocks, including overlapping OCR padding.
    const auto rendered = paint(source, blocks, {"New", "wrong code", "wrong URL"});
    require(rendered.bgra != source.bgra, "ordinary label rendered alongside technical spans");
    for (size_t i = 1; i < blocks.size(); ++i) {
        const auto [x, y, width, height] = blocks[i].box;
        for (int j = y; j < y + height; ++j)
            require(!std::memcmp(source.pixel(x, j), rendered.pixel(x, j), size_t(width) * 4),
                    "code and URL pixels remain byte-identical");
    }
}

static void boundaries(const Image &image) {
    // Column-major native input with baseline jitter, unequal heights, sparse
    // cells and a punctuation-only token that must survive in the raw result.
    std::vector<OcrResult> mixed{{"A B", {5, 10, 42, 22}}, {"-", {4, 60, 9, 18}},
                                 {"C", {130, 15, 28, 12}, {{132, 16, 25, 10}}, 0.8f},
                                 {"D", {270, 7, 45, 24}}, {"E", {268, 56, 36, 22}}};
    orderBlocks(mixed, false);
    require(mixed[0].text == "A B" && mixed[1].text == "C" && mixed[2].text == "D" &&
                mixed[3].text == "-" && mixed[4].text == "E", "geometry reading order");
    require(mixed[0].startsRow && !mixed[1].startsRow && !mixed[2].startsRow &&
                mixed[3].startsRow && !mixed[4].startsRow, "visual row boundaries");
    require(mixed[1].box.x == 130 && mixed[1].charBoxes.at(0).x == 132 && mixed[1].confidence == 0.8f,
            "retain geometry and confidence");
    std::vector<OcrResult> rtl{{"12.50", {10, 23, 44, 20}}, {"سعر", {124, 20, 80, 24}},
                               {"التالي", {123, 60, 74, 24}}};
    orderBlocks(rtl, true);
    require(rtl[0].text == "سعر" && rtl[1].text == "12.50" && rtl[2].text == "التالي" &&
                !rtl[1].startsRow && rtl[2].startsRow, "RTL blocks retain inline numeric order");
    std::vector<OcrResult> cells{{"A|B", {0, 0, 35, 18}},      {"C,D", {140, 0, 35, 18}},
                                 {"E", {280, 0, 35, 18}},      {"F", {0, 45, 35, 18}},
                                 {"G", {280, 45, 35, 18}},     {"H", {0, 90, 35, 18}},
                                 {"\"I\"", {140, 90, 35, 18}}, {"J", {280, 90, 35, 18}}};
    auto grid = OcrTableReconstructor::reconstruct(cells);
    require(grid.isTable && grid.rowCount == 3 && grid.colCount == 3 && grid.cells[1][1].empty(),
            "sparse grid");
    require(grid.toMarkdown().find("A\\|B") != std::string::npos &&
                grid.toCsv(false) == "A|B,\"C,D\",E\r\nF,,G\r\nH,\"\"\"I\"\"\",J",
            "escaping");
    require(!OcrTableReconstructor::hasTableStructure({cells[0], cells[1]}), "non table");
    grid.cells[0][0] = "中文<&>";
    const auto html = grid.toCfHtml();
    auto offset = [&](std::string_view key) {
        return std::stoull(html.substr(html.find(key) + key.size(), 10));
    };
    const auto start = offset("StartFragment:"), end = offset("EndFragment:");
    require(offset("StartHTML:") == html.find("<html>") && offset("EndHTML:") == html.size() &&
            start == html.find("<table>") && end == html.find("<!--EndFragment-->") &&
            html.substr(start, end - start).ends_with("</table>") &&
            html.find("<td>中文&lt;&amp;&gt;</td>") != html.npos &&
            html.find("<td></td>") != html.npos, "CF_HTML UTF8 offsets and escaping");
    std::vector<OcrResult> body{{"Title", {20, 5, 100, 32}}, {"This is", {10, 50, 190, 20}},
                                {"wrapped", {11, 75, 140, 20}}, {"甲", {10, 120, 80, 18}},
                                {"乙", {200, 120, 80, 18}}};
    orderBlocks(body, false);
    require(formatPage(body, "preserve", false) == "Title\nThis is\nwrapped\n甲\t乙" &&
            formatPage(body, "single_line", false) == "Title This is wrapped 甲 乙" &&
            formatPage(body, "smart_merge", false) == "Title\nThis is wrapped\n甲\t乙",
            "paragraph heading, wrapping and gutters");
    require(formatPage({{"中文段落", {10, 0, 120, 20}}, {"续行", {10, 26, 80, 20}}},
                       "smart_merge", false) == "中文段落续行", "CJK joined");
    auto longText = paint(image, {{"src", {48, 42, 110, 38}}}, {std::string(600, 'W')});
    require(longText.bgra != image.bgra, "long translation wraps without exception");
    Image black{80, 80, std::vector<uint8_t>(80 * 80 * 4)};
    black.pixel(5, 5)[3] = 255;
    require(!nonBlackFrame(black), "opaque black rejected");
    black.pixel(75, 75)[1] = 255;
    require(nonBlackFrame(black), "last of 64 samples");
    std::cout << "CF_HTML offsets, geometry, 64 samples and long text passed\n";
    std::stop_source cancelled;
    cancelled.request_stop();
    Options opts{"invalid-models", "auto", "cpu", "small", cancelled.get_token()};
    bool stopped = false;
    try {
        (void)recognize(image, opts);
    } catch (const std::runtime_error &e) {
        stopped = std::string_view(e.what()) == "cancelled";
    }
    require(stopped, "cancellation");
    opts.stop = {};
    fs::create_directories(opts.models);
    auto file = opts.models / "PP-OCRv6_det_small.onnx";
    std::string bytes = "\x08\x0a"
                        "synthetic invalid model";
    std::ofstream(file, std::ios::binary) << bytes;
    bool rejected = false;
    try {
        (void)recognize(image, opts);
    } catch (const std::runtime_error &e) {
        rejected = std::string_view(e.what()) == "model_digest_mismatch";
    }
    require(rejected && read(file) == bytes, "foreign model must not be patched");
    std::cout << "sparse grid, escaping, cancellation and pinned-model rejection passed\n";
}
static void scripts(Options opts) {
    struct Sample {
        const char *language;
        const wchar_t *face;
        const wchar_t *word;
    };
    Sample samples[] = {{"zh-CN", L"Microsoft YaHei", L"文字识别"},
                        {"ru", L"Arial", L"ПРИВЕТ"},
                        {"ko", L"Malgun Gothic", L"한국어"},
                        {"th", L"Tahoma", L"ภาษาไทย"},
                        {"ar", L"Tahoma", L"العربية"}};
    opts.engine = "cpu";
    for (auto &sample : samples) {
        auto image = fixture(sample.word, sample.face);
        saveImage(std::string(sample.language) + ".png", image);
        opts.language = sample.language;
        opts.tier = opts.language == "zh-CN" ? "medium" : "small";
        auto page = recognize(image, opts);
        std::string text;
        for (auto &b : page.blocks)
            text += b.text;
        std::cout << sample.language << " expected " << winrt::to_string(sample.word) << " got " << text
                  << std::endl;
        require(text == winrt::to_string(sample.word), "multilingual OCR");
    }
}
// Exercise real HGLOBALs and the owner HWND without replacing user data.
static void clipboardTests() {
    OcrTableGrid table{true, 2, 2, {{"表头", "B"}, {"<42>", "data"}}};
    static const auto format = RegisterClipboardFormatW(L"HTML Format");
    static HANDLE html{}, plain{};
    static bool opened{}, reject{};
    static int opens{}, closes{};
    ClipboardApi api{
        [](HWND w) -> BOOL {
            require(IsWindow(w) && !opened, "clipboard owner");
            ++opens;
            return opened = true;
        },
        []() -> BOOL {
            if (html) GlobalFree(std::exchange(html, nullptr));
            if (plain) GlobalFree(std::exchange(plain, nullptr));
            return TRUE;
        },
        [](UINT type, HANDLE memory) -> HANDLE {
            require(opened, "clipboard write outside transaction");
            if (type == format) return html = memory;
            require(type == CF_UNICODETEXT && html, "clipboard format order");
            if (reject) return nullptr;
            return plain = memory;
        },
        []() -> BOOL {
            ++closes;
            opened = false;
            return TRUE;
        }
    };
    for (bool markdown : {false, true}) {
        publishTable(table, markdown, api);
        auto a = static_cast<const char *>(GlobalLock(html));
        auto b = static_cast<const wchar_t *>(GlobalLock(plain));
        require(a && b && table.toCfHtml() == a &&
                winrt::to_string(b) == (markdown ? table.toMarkdown() : table.toTsv()), "dual clipboard formats");
        GlobalUnlock(html);
        GlobalUnlock(plain);
    }
    reject = true;
    bool failed = false;
    try { publishTable(table, false, api); } catch (const std::runtime_error &) { failed = true; }
    require(failed && !html && !plain && !opened && opens == 3 && closes == 3, "clipboard rollback");
    std::cout << "Win32 HTML + Unicode Markdown/TSV buffers and simulated rollback passed\n";
}
int wmain(int argc, wchar_t **argv) {
    try {
        if (argc == 2 && std::wstring_view(argv[1]) == L"--clipboard") {
            clipboardTests();
            return 0;
        }
        coop::ocr_translate::tests::modelInitGateTests();
        if (argc == 2 && std::wstring_view(argv[1]) == L"--model-init-gate") {
            std::cout << "OCR model initialization gate: 64 controlled handoffs and 12 public API close/reopen rounds passed\n";
            return 0;
        }
        // Match the host manifest so GDI and worker coordinates are physical pixels at 125%+ DPI.
        SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
        winrt::init_apartment();
        const auto rtl=decodeCtc({0,0,24,8},{0,1,0,0, 0,0,1,0, 0,0,0,1},{"","لا"," ","ب"},24,24,true);
        require(rtl.text=="ب لا" && rtl.charBoxes.size()==4 && rtl.charBoxes.front().x==16 &&
                rtl.charBoxes.back().x==0 && rtl.confidence==1.f,"CTC ligature alignment");
        wchar_t exe[32768]{};
        GetModuleFileNameW(nullptr, exe, 32768);
        fs::current_path(fs::path(exe).parent_path());
        require(fs::current_path().filename() == "sandbox", "sandbox");
        // Keep fallback assertions independent of models installed by the user.
        require(SetEnvironmentVariableW(L"APPDATA", fs::absolute("roaming").c_str()) != FALSE, "test roaming");
        std::ofstream("portable.flag");
        saveImage("test.png", fixture());
        auto image = loadImage("test.png");
        require(image.bgra == fixture().bgra, "WIC lossless");
        providers();
        waveProviders();
        coop::ocr_http_probe::cancellation();
        openAIEndpointTests();
        csvFormulaProtection();
        narrowTranslation();
        boundaries(image);
        busTests();
        workspaceAndPrewarmTests(argc > 1 ? fs::path(argv[1]) : fs::path{});
        Options opts{argc > 1 ? argv[1] : L""};
        for (auto engine : {"cpu", "windows", "directml"}) {
            opts.engine = engine;
            std::cout << engine << std::endl;
            auto page = recognize(image, opts);
            std::string text;
            for (auto &b : page.blocks) {
                std::cout << b.text << " " << b.box.x << "," << b.box.y << "," << b.box.width << ","
                          << b.box.height << " " << b.confidence << std::endl;
                text += b.text;
            }
            auto table = OcrTableReconstructor::reconstruct(page.blocks);
            require(page.blocks.size() == 4 && page.blocks[0].text == "HELLO" &&
                        page.blocks[1].text == "12345" && page.blocks[2].text == "WORLD" &&
                        page.blocks[3].text == "67890", "backend block order");
            std::cout << table.toMarkdown() << std::endl;
            require(text.find("HELLO") != text.npos && text.find("12345") != text.npos, "OCR content");
            require(table.isTable && table.rowCount == 2 && table.colCount == 2, "grid");
            require(table.toCsv(false) == "HELLO,12345\r\nWORLD,67890", "table content");
            if (opts.engine == "cpu") {
                auto overlay = paint(image, {page.blocks[0]}, {"你好"});
                require(overlay.bgra != image.bgra, "overlay changed");
                auto [x, y, w, h] = page.blocks[0].box;
                for (int j = 0; j < image.height; ++j)
                    for (int i = 0; i < image.width; ++i) {
                        if (i < x || j < y || i >= x + w || j >= y + h)
                            require(!std::memcmp(overlay.pixel(i, j), image.pixel(i, j), 4), "outside pixels");
                        require(overlay.pixel(i, j)[3] == image.pixel(i, j)[3], "alpha");
                    }
                saveImage("overlay.png", overlay);
            }
        }
        scripts(opts);
        return 0;
    } catch (const winrt::hresult_error &e) {
        std::cerr << std::hex << e.code().value << " " << winrt::to_string(e.message()) << std::endl;
    } catch (const std::exception &e) {
        std::cerr << e.what() << std::endl;
    }
    return 1;
}
