// Purpose: Append timing records only in an opted-in portable installation
// Entry: CaptureTrace::begin, CaptureTrace::log
// Layer: L4 capture_snip
// Thread: UI and capture workers
// Ownership: One append handle until process exit
// License: GPL-3.0
#include "CaptureTrace.h"
#include <atomic>
#include <cstdio>
#include <filesystem>
#include <wrl/wrappers/corewrappers.h>
namespace coop::capture_snip {
namespace {
HANDLE openLog() noexcept {
    wchar_t opt[2]{};
    if (GetEnvironmentVariableW(L"COOP_CAPTURE_DIAG", opt, 2) != 1 || opt[0] != L'1')
        return nullptr;
    try {
        std::wstring exe(32768, L'\0');
        auto len = GetModuleFileNameW(nullptr, exe.data(), static_cast<DWORD>(exe.size()));
        if (!len || len >= exe.size()) return nullptr;
        exe.resize(len);
        auto root = std::filesystem::path(exe).parent_path();
        if (!std::filesystem::is_regular_file(root / L"portable.flag")) return nullptr;
        auto data = root / L"data";
        std::filesystem::create_directory(data);
        if (GetFileAttributesW(data.c_str()) & FILE_ATTRIBUTE_REPARSE_POINT) return nullptr;
        auto path = data / L"capture-diag.log";
        return CreateFileW(path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_ALWAYS, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    } catch (...) { return nullptr; }
}
HANDLE sink() noexcept {
    static Microsoft::WRL::Wrappers::FileHandle file([] {
        auto handle = openLog();
        return handle ? handle : INVALID_HANDLE_VALUE;
    }());
    return file.Get();
}
}
CaptureTrace CaptureTrace::begin() noexcept {
    static std::atomic<unsigned> sequence{};
    const auto handle = sink();
    if (!handle || handle == INVALID_HANDLE_VALUE) return {};
    return {++sequence, Clock::now()};
}
void CaptureTrace::log(const char *stage, HRESULT hr, Clock::time_point since) const noexcept {
    if (!id) return;
    const auto saved = GetLastError();
    const auto now = Clock::now();
    using namespace std::chrono;
    char line[256];
    const auto length = std::snprintf(line, sizeof(line),
        "tick=%llu pid=%lu tid=%lu id=%u us=%lld stage=%s dt_us=%lld hr=%08lX\n",
        GetTickCount64(), GetCurrentProcessId(), GetCurrentThreadId(), id,
        duration_cast<microseconds>(now - start).count(), stage,
        since == Clock::time_point{} ? 0LL : duration_cast<microseconds>(now - since).count(),
        static_cast<unsigned long>(hr));
    DWORD written{};
    if (length > 0 && length < static_cast<int>(sizeof(line)))
        WriteFile(sink(), line, static_cast<DWORD>(length), &written, nullptr);
    SetLastError(saved);
}
} // namespace coop::capture_snip
