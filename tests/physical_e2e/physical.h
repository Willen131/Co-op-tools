// Purpose: shared black-box desktop test interface.
// Entry: suite_a, suite_b, suite_c, Context::record.
// Scope: public Win32 APIs and release programs only.
// Thread: foreground controller owns the message queue.
// Ownership: Context borrows both PIDs and the checkerboard.
// Failure: absent evidence fails the aggregate verdict.
#pragma once
#include <windows.h>
#include <atomic>
#include <filesystem>
#include <initializer_list>
#include <string>
#include <string_view>
#include <vector>

namespace physical {
struct Evidence {
    std::string id;
    bool pass;
    std::string detail;
};
struct Context {
    DWORD host_pid{}, shell_pid{};
    ULONGLONG shellObservedAt{};
    std::filesystem::path release, work;
    std::string fixtureToken;
    HWND target{};
    RECT rect{};
    std::vector<Evidence> events;
    HANDLE job{};
    std::atomic_bool inputFailed{};
    void record(std::string id, bool pass, std::string detail);
};
void pump(DWORD ms);
bool input_desktop();
UINT sendFixtureInput(UINT count, INPUT* packet, int size);
bool key(WORD vk);
bool chord(std::initializer_list<WORD> keys);
bool click(int x, int y);
HWND visible(DWORD pid, const wchar_t* class_name);
std::string utf8(std::wstring_view text);
void create_target(Context&);
void suite_a(Context&);
void suite_b(Context&);
void suite_c(Context&,bool diagnostic=false);
void suite_pages(Context&);
int suite_tail_child(int argc,wchar_t** argv);
bool capture_self_test();
inline constexpr COLORREF colors[]{RGB(230,57,70), RGB(42,157,143), RGB(233,196,106), RGB(35,133,193)};
inline constexpr int target_w = 480, target_h = 320;
}
