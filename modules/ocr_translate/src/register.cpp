// Purpose: CommandBus jobs, workspace bridge, local result handoff and async prewarm
// Entry: Register, SetWorkspaceLauncher
// Layer: L4 ocr_translate
// Thread: UI-Thread dispatch, Worker-Pool inference and translation
// Ownership: request-scoped values and RAII resources
// License: GPL-3.0
#include "../register.h"
#include "translate.h"
#include "result_json.h"
#include "table.h"
#include "desktop.h"
#include <cmath>
#include <cstdio>
#include <sstream>
#if defined(COOP_OCR_HAS_UI_D2D)
#include <coop/ui_d2d/Acrylic.h>
#endif
#include <windows.h>
#include <roapi.h>
#include <shlobj.h>
#include <winrt/Windows.Data.Json.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <atomic>
#include <fstream>
#include <mutex>
#include <optional>
#include <thread>

namespace coop::ocr_translate {
namespace {
using namespace winrt;
using namespace winrt::Windows::Data::Json;
using WorkspaceLauncherFn = void (*)(std::wstring_view) noexcept;

std::atomic<WorkspaceLauncherFn> g_workspaceLauncher{nullptr};
std::atomic<ConsentPrompt> g_consentPromptForTest{nullptr};

struct Apartment {
    HRESULT status = RoInitialize(RO_INIT_MULTITHREADED);
    Apartment() {
        if (status != RPC_E_CHANGED_MODE)
            check_hresult(status);
    }
    ~Apartment() {
        if (SUCCEEDED(status)) {
            RoUninitialize();
        }
    }
};
struct Job {
    fs::path image, folder;
    fs::path csv;
    std::optional<Rect> region, position;
    std::string mode{"smart_merge"}, clipboard;
    Desktop *desktop{};
    bool pin{};
    std::string text;
    Options ocr;
    Plan plan;
    bool translate{};
};
fs::path exeDir() {
    wchar_t buf[32768]{};
    DWORD n = GetModuleFileNameW(nullptr, buf, 32768);
    if (!n || n == 32768)
        throw std::runtime_error("executable_path");
    return fs::path(buf).parent_path();
}
// Opt-in WU02 diagnostic only. Never serialize requests, text, image bytes,
// clipboard data or path values; the normal product path performs no file I/O.
void traceOcrPhase(const char* phase) noexcept {
    static const bool enabled = []() noexcept {
        wchar_t value[2]{};
        return GetEnvironmentVariableW(L"COOP_WU02_OCR_TRACE", value, 2)==1 && value[0]==L'1';
    }();
    if (!enabled) return;
    try {
        static const fs::path destination = []() -> fs::path {
            const auto exe = exeDir(), theme = exe.parent_path(), run = theme.parent_path();
            const auto wu02 = run.parent_path(), build = wu02.parent_path(), data = exe/L"data";
            if (exe.filename()!=L"portable" || wu02.filename()!=L"wu02" || build.filename()!=L".build")
                return {};
            const auto palette = theme.filename().native();
            if (palette!=L"clay-light" && palette!=L"clay-dark" &&
                palette!=L"blue-light" && palette!=L"blue-dark") return {};
            const auto id = run.filename().native();
            if (id.size()!=36) return {};
            for (size_t i=0; i<id.size(); ++i) {
                const auto ch=id[i];
                const bool separator=i==8 || i==13 || i==18 || i==23;
                if (separator ? ch!=L'-' : !((ch>=L'0' && ch<=L'9') ||
                    (ch>=L'a' && ch<=L'f') || (ch>=L'A' && ch<=L'F'))) return {};
            }
            const auto ordinary = [](const fs::path& path, bool directory) {
                const auto attrs = GetFileAttributesW(path.c_str());
                return attrs!=INVALID_FILE_ATTRIBUTES && !(attrs&FILE_ATTRIBUTE_REPARSE_POINT) &&
                    ((attrs&FILE_ATTRIBUTE_DIRECTORY)!=0)==directory;
            };
            // No reparse points at any directory on the way to the staged data.
            for (auto dir=data; !dir.empty();) {
                if (!ordinary(dir,true)) return {};
                auto parent=dir.parent_path();
                if (parent==dir) break;
                dir=std::move(parent);
            }
            if (!ordinary(exe/L"portable.flag",false) || !ordinary(data/L"pure_offline.flag",false))
                return {};
            return data/L"wu02-ocr-phase.log";
        }();
        if (destination.empty()) return;
        LARGE_INTEGER counter{};
        if (!QueryPerformanceCounter(&counter) || counter.QuadPart<=0) return;
        winrt::handle file(CreateFileW(destination.c_str(), FILE_APPEND_DATA|FILE_READ_ATTRIBUTES,
            FILE_SHARE_READ|FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS,
            FILE_ATTRIBUTE_NORMAL|FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
        if (!file) return;
        BY_HANDLE_FILE_INFORMATION identity{};
        if (!GetFileInformationByHandle(file.get(),&identity) || identity.nNumberOfLinks!=1 ||
            (identity.dwFileAttributes&(FILE_ATTRIBUTE_REPARSE_POINT|FILE_ATTRIBUTE_DIRECTORY))) return;
        char line[128]{};
        const int length = sprintf_s(line, "%lld %s\n", counter.QuadPart, phase);
        if (length<=0) return;
        DWORD written{};
        (void)WriteFile(file.get(),line,static_cast<DWORD>(length),&written,nullptr);
    } catch (...) {
        // Diagnostics cannot alter OCR control flow, success, or failure.
    }
}

void write(const fs::path &path, std::string_view data) {
    std::ofstream out;
    out.exceptions(std::ios::failbit | std::ios::badbit);
    out.open(path, std::ios::binary);
    out.write(data.data(), static_cast<std::streamsize>(data.size()));
    out.close();
}
void commitResult(const fs::path &folder, std::string_view data) {
    const auto tmp = folder / L"result.tmp";
    {
        winrt::handle file(CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                       FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
        if (!file) throw_last_error();
        while (!data.empty()) {
            auto chunk = static_cast<DWORD>(std::min<size_t>(data.size(), 1u << 20));
            DWORD written{};
            if (!WriteFile(file.get(), data.data(), chunk, &written, nullptr) || written != chunk)
                throw std::runtime_error("result_write");
            data.remove_prefix(written);
        }
        if (!FlushFileBuffers(file.get())) throw_last_error();
    }
    fs::rename(tmp, folder / L"result.json");
}
std::string get(JsonObject const &obj, const wchar_t *key, const wchar_t *fallback = L"") {
    return to_string(obj.GetNamedString(key, fallback));
}
bool token(std::string_view s, size_t maxSize) {
    return !s.empty() && s.size() <= maxSize &&
           s.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") == s.npos;
}
void validatePath(const fs::path &p) {
    auto s = p.native();
    if (!p.is_absolute() || s.size() < 4 || s[1] != L':' || s.find(L':', 2) != s.npos ||
        s.find(L'\0') != s.npos || GetDriveTypeW(p.root_path().c_str()) == DRIVE_REMOTE)
        throw std::invalid_argument("local_image_path");
}
std::wstring utf8ToWideStrict(std::string_view utf8) {
    if (utf8.empty() || utf8.size() > 32768 ||
        utf8.find_first_of("\r\n") != utf8.npos || utf8.find('\0') != utf8.npos)
        return {};
    int needed = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(),
                                     static_cast<int>(utf8.size()), nullptr, 0);
    if (needed <= 0)
        return {};
    std::wstring wide(static_cast<size_t>(needed), L'\0');
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(),
                            static_cast<int>(utf8.size()), wide.data(), needed) != needed)
        return {};
    return wide;
}

bool confirmOutbound(const Job &job, const fs::path &sharedData) noexcept {
    if (isPureOfflineLocked(sharedData))
        return false;
    try {
        std::wstring providers;
        for (const auto &engine : job.plan.engines) {
            if (engine == "glossary")
                continue;
            if (!providers.empty())
                providers += L" / ";
            if (engine == "openai") providers += to_hstring(job.plan.endpoint);
            else if (engine == "web") providers += L"Google → Bilibili Index-Translate";
            else if (engine == "index_translate") providers += L"Bilibili Index-Translate";
            else providers += engine == "google" ? L"Google" : L"DeepL";
        }
        std::wstring preview = job.region ? L"所选屏幕区域中的文字" : job.image.empty()
                                   ? std::wstring(to_hstring(job.text)).substr(0, 240)
                                   : job.image.filename().wstring();
        if (auto hook = g_consentPromptForTest.load(std::memory_order_acquire)) {
            const std::wstring title = L"确认发送到在线翻译服务";
            const std::wstring body = L"将向 " + providers + L" 发送文本：\n" + preview;
            return hook(title, body, L"允许发送") && !isPureOfflineLocked(sharedData);
        }
#if defined(COOP_OCR_HAS_UI_D2D)
        coop::ui_d2d::AcrylicConfirmRequest req{};
        req.title = coop::ui_d2d::ResolveHudText("confirm.outbound.title");
        req.message = coop::ui_d2d::ResolveHudText("confirm.outbound.body");
        req.confirmLabel = coop::ui_d2d::ResolveHudText("confirm.outbound.action");
        req.details.push_back({L"服务", providers});
        req.details.push_back({L"目标语种", std::wstring(to_hstring(job.plan.target))});
        if (!preview.empty())
            req.details.push_back({L"摘要", preview});
        req.destructive = true;
        req.revalidateBeforeConfirm = [sharedData]() { return !isPureOfflineLocked(sharedData); };
        return coop::ui_d2d::ShowAcrylicConfirm(req) == coop::ui_d2d::AcrylicConfirmResult::Confirmed &&
               !isPureOfflineLocked(sharedData);
#else
        return false;
#endif
    } catch (...) {
        return false;
    }
}

int coordinate(JsonObject const &obj, const wchar_t *key) {
    auto n = obj.GetNamedNumber(key);
    if (!std::isfinite(n) || n < INT_MIN || n > INT_MAX || std::trunc(n) != n)
        throw std::invalid_argument("region");
    return static_cast<int>(n);
}

std::optional<Rect> parseRegion(JsonObject const &obj) {
    if (!obj.HasKey(L"region") && !obj.HasKey(L"width") && !obj.HasKey(L"height"))
        return {};
    auto region = obj.HasKey(L"region") ? obj.GetNamedObject(L"region") : obj;
    Rect area{coordinate(region, L"x"), coordinate(region, L"y"),
              coordinate(region, L"width"), coordinate(region, L"height")};
    if (area.width <= 0 || area.height <= 0)
        throw std::invalid_argument("region");
    return area;
}

std::optional<Job> parse(const Summon &request, Desktop &desktop) {
    Job job;
    job.desktop = &desktop;
    auto exe = exeDir(), sharedData = resolveSharedDataRoot(), data = sharedData / L"ocr";
    job.plan.dataRoot = sharedData;
    job.ocr.models = resolveModelsDir(exe, sharedData);
    job.translate = request.tool == ToolId::Translate;
    if (request.payload.empty() || request.payload.size() > 1048576 || request.payload.front() != '{')
        throw std::invalid_argument("payload");
    auto obj = JsonObject::Parse(to_hstring(request.payload));
    job.region = parseRegion(obj);
    job.mode = get(obj, L"lineBreakMode", L"smart_merge");
    if (job.mode != "preserve" && job.mode != "smart_merge" && job.mode != "single_line")
        throw std::invalid_argument("line_break_mode");
    job.clipboard = get(obj, L"copyTable");
    if (!job.clipboard.empty() && job.clipboard != "tsv" && job.clipboard != "markdown")
        throw std::invalid_argument("copy_table");
    job.csv = std::wstring(obj.GetNamedString(L"exportCsv", L""));
    if (!job.csv.empty()) {
        validatePath(job.csv);
        if (_wcsicmp(job.csv.extension().c_str(), L".csv") != 0)
            throw std::invalid_argument("csv_extension");
    }
    auto id = get(obj, L"id");
    if (!token(id, 64))
        throw std::invalid_argument("id");
    job.folder = data / L"jobs" / ("job-" + id);
    job.image = std::wstring(obj.GetNamedString(L"image", L""));
    job.text = get(obj, L"text");
    job.ocr.language = get(obj, L"language", L"auto");
    job.ocr.engine = get(obj, L"engine", L"auto");
    job.ocr.tier = get(obj, L"tier", L"small");
    if (!token(job.ocr.language, 35) || (job.ocr.tier != "medium" && job.ocr.tier != "small") ||
        (job.ocr.engine != "directml" && job.ocr.engine != "auto" && job.ocr.engine != "cpu" &&
         job.ocr.engine != "windows"))
        throw std::invalid_argument("ocr_options");
    if (job.translate) {
        auto &plan = job.plan;
        plan.target = get(obj, L"target", L"zh-CN");
        plan.source = job.ocr.language;
        if (!token(plan.target, 35) || plan.target == "auto")
            throw std::invalid_argument("target");
        if (obj.HasKey(L"engines")) {
            for (auto item : obj.GetNamedArray(L"engines")) {
                auto name = to_string(item.GetString());
                if (!validEngine(name) || plan.engines.size() >= 4 ||
                    std::find(plan.engines.begin(), plan.engines.end(), name) != plan.engines.end())
                    throw std::invalid_argument("engines");
                plan.engines.push_back(name);
            }
        } else
            plan.engines = {"glossary"};
        if (plan.engines.empty())
            throw std::invalid_argument("engines");
        if (std::ranges::find(plan.engines, "openai") != plan.engines.end()) {
            plan.endpoint = get(obj, L"openaiEndpoint", L"https://api.openai.com/v1");
            plan.model = get(obj, L"openaiModel", L"gpt-4o-mini");
            validateOpenAI(plan);
        }
        if (obj.HasKey(L"glossary"))
            for (auto pair : obj.GetNamedObject(L"glossary"))
                plan.glossary.emplace(to_string(pair.Key()), to_string(pair.Value().GetString()));
        plan.online = obj.GetNamedBoolean(L"online", false);
    }
    if (int(!job.image.empty()) + int(!job.text.empty()) + int(job.region.has_value()) != 1 ||
        (!job.translate && !job.text.empty()))
        throw std::invalid_argument("source");
    if (!job.image.empty())
        validatePath(job.image);
    if (job.translate && job.text.empty()) {
        job.plan.overlay = true;
        job.position = job.region ? job.region : desktop.origin(job.image);
        if (!job.region && (obj.HasKey(L"x") || obj.HasKey(L"y")))
            job.position = Rect{coordinate(obj, L"x"), coordinate(obj, L"y")};
        job.pin = obj.GetNamedBoolean(L"pin", true);
    }
    if (job.plan.online) {
        if (isPureOfflineLocked(sharedData))
            job.plan.online = false;
        else if (!obj.GetNamedBoolean(L"userConfirmedOutbound", false) && !confirmOutbound(job, sharedData))
            return std::nullopt;
    }
    fs::create_directories(job.folder.parent_path());
    if (!fs::create_directory(job.folder))
        throw std::invalid_argument("duplicate_id");
    traceOcrPhase("job_parsed");
    return job;
}

void exportCsv(const fs::path &path, const std::string &csv) {
    winrt::handle file(CreateFileW(path.c_str(), GENERIC_WRITE | DELETE, 0, nullptr,
                                   CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!file)
        throw std::runtime_error("csv_create");
    DWORD n{};
    if (!WriteFile(file.get(), csv.data(), static_cast<DWORD>(csv.size()), &n, nullptr) || n != csv.size()) {
        FILE_DISPOSITION_INFO discard{TRUE};
        SetFileInformationByHandle(file.get(), FileDispositionInfo, &discard, sizeof(discard));
        throw std::runtime_error("csv_write");
    }
}

bool managedPin(const fs::path& file,const fs::path& dir) {
    if (!dir.is_absolute() || file.parent_path()!=dir || file.extension()!=L".png") return false;
    const auto name=file.stem().wstring();
    GUID id{};
    if (name.size()!=38 || name.front()!=L'{' || name.back()!=L'}' || FAILED(CLSIDFromString(name.c_str(),&id))) return false;
    for (const auto& path:{dir.parent_path(),dir,file}) {
        const auto attrs=GetFileAttributesW(path.c_str());
        if (attrs==INVALID_FILE_ATTRIBUTES || (attrs&FILE_ATTRIBUTE_REPARSE_POINT)) return false;
    }
    return true;
}
Image consumeImage(const fs::path& file) {
    if (!managedPin(file,resolveSharedDataRoot()/L"PinOcr")) return loadImage(file);
    winrt::handle lease(CreateFileW(file.c_str(),DELETE,FILE_SHARE_READ|FILE_SHARE_DELETE,nullptr,
        OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT|FILE_FLAG_DELETE_ON_CLOSE,nullptr));
    if (!lease) throw_last_error();
    return loadImage(file);
}
void process(Job &job, ResultJson &result) {
    check(job.ocr.stop);
    Lines lines;
    Page page;
    std::optional<Image> image;
    if (!job.image.empty() || job.region) {
        traceOcrPhase("image_begin");
        image = job.region ? captureRegion(*job.region) : consumeImage(job.image);
        traceOcrPhase("image_end");
        traceOcrPhase("recognize_begin");
        page = recognize(*image, job.ocr);
        traceOcrPhase("recognize_end");
        result.put("backend", page.backend);
        result.put("fallback", page.fallback);
        result.number("width", image->width);
        result.number("height", image->height);
        if (page.blocks.empty())
            throw std::runtime_error("no_text");
        traceOcrPhase("table_begin");
        auto table = OcrTableReconstructor::reconstruct(page.blocks);
        traceOcrPhase("table_end");
        check(job.ocr.stop);
        result.blocks(page.blocks);
        lines.reserve(page.blocks.size());
        for (const auto &block : page.blocks) lines.push_back(block.text);
        result.put("text", formatPage(page.blocks, job.mode, table.isTable));
        if (table.isTable) {
            auto markdown = table.toMarkdown(), csv = table.toCsv();
            result.put("markdown", markdown);
            result.put("tsv", table.toTsv());
            write(job.folder / L"table.md", markdown);
            write(job.folder / L"table.csv", csv);
            if (!job.csv.empty()) exportCsv(job.csv, csv);
            if (!job.clipboard.empty()) table.copyToClipboard(job.clipboard == "markdown");
        } else if (!job.clipboard.empty() || !job.csv.empty())
            throw std::runtime_error("no_table");
    } else
        lines.push_back(job.text);
    if (job.translate) {
        auto results = compare(lines, job.plan);
        result.translations(results);
        bool success = false;
        for (auto &t : results) {
            check(job.ocr.stop);
            if (!success && t.error.empty()) {
                if (image) {
                    auto painted = paint(*image, page.blocks, t.lines, job.plan.target);
                    saveImage(job.folder / L"translated.png", painted);
                    result.put("overlay", "translated.png");
                    if (job.pin) {
                        auto bounds = job.position.value_or(Rect{});
                        bounds.width = painted.width;
                        bounds.height = painted.height;
                        job.desktop->post([ui = job.desktop, file = job.folder / L"translated.png",
                                           bounds, position = job.position.has_value(), stop = job.ocr.stop] {
                            if (!stop.stop_requested()) ui->pin(file, bounds, position);
                        });
                    }
                }
                result.put("selected", t.engine);
                success = true;
            }
        }
        if (!success)
            throw std::runtime_error(job.plan.online ? "translation_failed" : "offline_or_glossary_miss");
    }
    check(job.ocr.stop);
    result.put("status", "ok");
}
void execute(Job &job) {
    traceOcrPhase("apartment_begin");
    Apartment apartment;
    traceOcrPhase("apartment_end");
    ResultJson result;
    try {
        process(job, result);
    } catch (const MissingLanguage &e) {
        result.put("status", "missing_language");
        result.put("message", e.what());
        result.put("settings", "ms-settings:regionlanguage");
    } catch (const hresult_error &e) {
        result.put("status", "error");
        result.number("hresult", e.code().value);
    } catch (const std::exception &e) {
        result.put("status", job.ocr.stop.stop_requested() ? "cancelled" : "error");
        result.put("error", e.what());
    }
    traceOcrPhase("commit_begin");
    commitResult(job.folder, result.finish());
    traceOcrPhase("commit_end");
}

class Module final : public IToolModule {
    std::mutex workerMutex;
    std::atomic<bool> busy{};
    std::jthread worker;
    bool isOcr{};
    std::shared_ptr<Desktop> desktop;

    void scan(Rect area) {
        if (busy.exchange(true)) return;
        bool tracked = false;
        try {
            desktop->prepare();
            std::jthread prevWorker;
            {
                std::lock_guard lock(workerMutex);
                if (worker.joinable())
                    prevWorker = std::move(worker);
            }
            if (prevWorker.joinable())
                prevWorker.join();
            desktop->beginAsync();
            tracked = true;
            std::lock_guard lock(workerMutex);
            worker = std::jthread([this, area](std::stop_token stop) {
                struct Guard {
                    Module *self;
                    ~Guard() {
                        self->busy = false;
                        self->desktop->endAsync();
                    }
                } guard{this};
                try {
                    Apartment apt;
                    auto frame = captureRegion(area);
                    check(stop);
                    auto path = desktop->transfer(frame, area);
                    desktop->post([path, stop] {
                        if (!stop.stop_requested())
                            if (auto launch = g_workspaceLauncher.load()) launch(path.native());
                    });
                } catch (...) {
#if defined(COOP_OCR_HAS_UI_D2D)
                    try {
                        desktop->post([stop] {
                            if (!stop.stop_requested())
                                ui_d2d::ShowGlobalToastKey("common.failed", {ui_d2d::ToastTone::Error});
                        });
                    } catch (...) {}
#endif
                }
            });
        } catch (...) {
            if (tracked) desktop->endAsync();
            busy = false;
            desktop->tryTeardownSink();
            throw;
        }
    }

    Status interactive(std::optional<Rect> area = {}) {
        if (!g_workspaceLauncher.load()) return Status::Failed;
        if (busy.load()) return Status::Busy;
        desktop->prepare();
        if (area) scan(*area);
        else if (!desktop->select([this](Rect selected) { scan(selected); }))
            return Status::Busy;
        triggerPrewarmAsync();
        return Status::Ok;
    }

    static void triggerPrewarmAsync(const fs::path *knownShared = nullptr) noexcept {
        try {
            auto exe = exeDir();
            const fs::path sharedData = knownShared ? *knownShared : resolveSharedDataRoot();
            startPrewarm(resolveModelsDir(exe, sharedData), true);
        } catch (...) {
        }
    }

    Status launchWorkspace(std::string_view payload) noexcept {
        auto launcher = g_workspaceLauncher.load(std::memory_order_acquire);
        if (!launcher)
            return Status::Failed;
        if (payload.empty() || payload == "show") {
            launcher(std::wstring_view{});
            triggerPrewarmAsync();
            return Status::Ok;
        }
        try {
            std::wstring wide = utf8ToWideStrict(payload);
            if (wide.empty())
                return Status::InvalidArgument;
            const fs::path path(wide);
            validatePath(path);
            const fs::path sharedData = resolveSharedDataRoot();
            if (managedPin(path, sharedData / L"PinOcr"))
                desktop->adoptPinLease(path);
            launcher(wide);
            triggerPrewarmAsync(&sharedData);
            return Status::Ok;
        } catch (const std::invalid_argument &) {
            return Status::InvalidArgument;
        } catch (...) {
            return Status::Failed;
        }
    }

  public:
    Module(bool ocr, std::shared_ptr<Desktop> ui) : isOcr(ocr), desktop(std::move(ui)) {
    }
    ~Module() override {
        if (isOcr && desktop)
            desktop->cancel();
        std::jthread toJoin;
        {
            std::lock_guard lock(workerMutex);
            worker.request_stop();
            toJoin = std::move(worker);
        }
        if (toJoin.joinable())
            toJoin.join();
        if (isOcr)
            releasePrewarm();
        else
            clearTranslationCache();
    }
    Status OnSummon(const Summon &command) noexcept override {
        if (command.tool == ToolId::Ocr) {
            if (command.payload == "warmup") {
                triggerPrewarmAsync();
                return Status::Ok;
            }
            try {
                if (command.payload.empty() || command.payload == "show" || command.payload == "region")
                    return interactive();
                if (command.payload.starts_with("region ")) {
                    Rect r{};
                    std::istringstream args{std::string(command.payload.substr(7))};
                    std::string extra;
                    if (!(args >> r.x >> r.y >> r.width >> r.height) || args >> extra ||
                        r.width <= 0 || r.height <= 0)
                        return Status::InvalidArgument;
                    return interactive(r);
                }
                if (command.payload.starts_with('{') && command.payload.size() <= 1048576) {
                    Apartment apt;
                    auto obj = JsonObject::Parse(to_hstring(command.payload));
                    if (!obj.HasKey(L"id"))
                        if (auto area = parseRegion(obj)) return interactive(area);
                }
            } catch (...) {
                return Status::InvalidArgument;
            }
            if (command.payload == "workspace")
                return launchWorkspace({});
            if (command.payload.front() != '{')
                return launchWorkspace(command.payload);
        } else if (command.tool == ToolId::Translate) {
            if (command.payload.empty())
                return g_workspaceLauncher.load() ? launchWorkspace({}) : Status::Ok;
            if (command.payload == "show") return Status::Unsupported;
        }
        if (busy.exchange(true))
            return Status::Busy;
        Status error = Status::Failed;
        try {
            Apartment apartment;
            auto job = parse(command, *desktop);
            if (!job) {
                busy = false;
                desktop->tryTeardownSink();
                return Status::Failed;
            }
            std::jthread prevWorker;
            {
                std::lock_guard lock(workerMutex);
                if (worker.joinable())
                    prevWorker = std::move(worker);
            }
            if (prevWorker.joinable())
                prevWorker.join();
            if (job->pin)
                desktop->prepare();
            desktop->beginAsync();
            bool tracked = true;
            try {
                std::lock_guard lock(workerMutex);
                worker = std::jthread([this, work = std::move(*job)](std::stop_token stop) mutable {
                    traceOcrPhase("worker_enter");
                    struct Guard {
                        Module *self;
                        ~Guard() {
                            self->busy = false;
                            self->desktop->endAsync();
                        }
                    } guard{this};
                    work.ocr.stop = work.plan.stop = stop;
                    try {
                        execute(work);
                    } catch (...) {
                        traceOcrPhase("worker_catch");
                        try {
                            traceOcrPhase("error_commit_begin");
                            commitResult(work.folder, R"({"status":"error","error":"result_write"})");
                            traceOcrPhase("error_commit_end");
                        } catch (...) {
                        }
                    }
                });
                tracked = false;
            } catch (...) {
                if (tracked) desktop->endAsync();
                throw;
            }
            return Status::Ok;
        } catch (const std::invalid_argument &) {
            error = Status::InvalidArgument;
        } catch (const hresult_error &) {
            error = Status::InvalidArgument;
        } catch (...) {
        }
        busy = false;
        desktop->tryTeardownSink();
        return error;
    }
    void OnDismiss() noexcept override {
        if (isOcr) desktop->cancel();
        {
            std::lock_guard lock(workerMutex);
            worker.request_stop();
        }
        if (isOcr) desktop->releaseUnused(true);
        desktop->tryTeardownSink();
    }
    void OnTrimMemory(TrimLevel level) noexcept override {
        if (level == TrimLevel::Critical)
            OnDismiss();
        if (isOcr)
            releasePrewarm();
        else if (level != TrimLevel::Idle)
            clearTranslationCache();
        std::jthread finished;
        {
            std::lock_guard lock(workerMutex);
            if (!busy.load() && worker.joinable() &&
                WaitForSingleObject(worker.native_handle(), 0) == WAIT_OBJECT_0) {
                finished = std::move(worker);
            }
        }
        if (finished.joinable())
            finished.join();
        if (isOcr) {
            desktop->releaseUnused(level == TrimLevel::Critical);
            desktop->tryTeardownSink();
        }
        if (isOcr && level == TrimLevel::Critical && !busy.load())
            SetProcessWorkingSetSize(GetCurrentProcess(), SIZE_T(-1), SIZE_T(-1));
    }
    void OnPowerStateChange(PowerState state) noexcept override {
        if (state == PowerState::Suspend) {
            OnDismiss();
            if (isOcr)
                releasePrewarm();
        }
    }
};
} // namespace

void SetWorkspaceLauncher(void (*launcher)(std::wstring_view) noexcept) noexcept {
    g_workspaceLauncher.store(launcher, std::memory_order_release);
}

void setConsentPromptForTest(ConsentPrompt prompt) noexcept {
    g_consentPromptForTest.store(prompt, std::memory_order_release);
}

Status Register(CommandBus &bus) noexcept {
    try {
        auto ui = std::make_shared<Desktop>(bus);
        auto ocr = std::make_unique<Module>(true, ui);
        auto translate = std::make_unique<Module>(false, ui);
        auto status = bus.Register(ToolId::Ocr, std::move(ocr));
        if (status != Status::Ok)
            return status;
        status = bus.Register(ToolId::Translate, std::move(translate));
        if (status != Status::Ok)
            (void)bus.Unregister(ToolId::Ocr);
        else try {
            const auto dir=resolveSharedDataRoot()/L"PinOcr";
            std::error_code ec;
            if (!(GetFileAttributesW(dir.c_str())&FILE_ATTRIBUTE_REPARSE_POINT))
                for(fs::directory_iterator it(dir,ec),end; !ec && it!=end; it.increment(ec))
                    if (managedPin(it->path(),dir)) DeleteFileW(it->path().c_str());
        } catch (...) {}
        return status;
    } catch (...) {
        return Status::Failed;
    }
}
} // namespace coop::ocr_translate
