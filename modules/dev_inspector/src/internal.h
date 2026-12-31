// Purpose: Shared Windows primitives and private module factories
// Entry: Module
// Layer: L4 dev_inspector
// Thread: UI thread
// Ownership: Module scoped, no persistent data
// License: GPL-3.0
#pragma once
#include "../register.h"
#include <windows.h>
#include <wrl/client.h>
#include <charconv>
#include <string>
#include <optional>
#include <vector>
#include <algorithm>
#include <format>
#include <utility>
#include <stdexcept>
namespace coop::dev_inspector {
using Microsoft::WRL::ComPtr;
using View = std::string_view;
constexpr Status ok = Status::Ok, invalid = Status::InvalidArgument, fail = Status::Failed;
struct Close {
    void operator()(HANDLE h) const noexcept {
        if (h != INVALID_HANDLE_VALUE)
            CloseHandle(h);
    }
};
using Handle = std::unique_ptr<void, Close>;
template <class T> bool parse(View s, T &n) {
    if (s.empty())
        return false;
    const auto [p, e] = std::from_chars(s.data(), s.data() + s.size(), n);
    return e == std::errc{} && p == s.data() + s.size();
}
inline std::wstring wide(View s) {
    if (s.empty())
        return {};
    const int n = static_cast<int>(s.size());
    const int len = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), n, nullptr, 0);
    if (!len)
        throw std::invalid_argument("UTF-8");
    std::wstring out(len, 0);
    if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), n, out.data(), len))
        throw std::invalid_argument("UTF-8");
    return out;
}
struct Module : IToolModule {
    CommandBus *bus{};
    Status OnRegister(CommandBus &b) noexcept override {
        bus = &b;
        return ok;
    }
    Status OnSummon(const Summon &cmd) noexcept final {
        try {
            if (cmd.payload.size() > 4096 || cmd.payload.find('\0') != View::npos)
                return invalid;
            return run(cmd.payload);
        } catch (const std::invalid_argument &) {
            return invalid;
        } catch (...) {
            return fail;
        }
    }
    virtual Status run(View) = 0;
    void OnTrimMemory(TrimLevel) noexcept override {}
    void OnPowerStateChange(PowerState state) noexcept override {
        if (state == PowerState::Suspend)
            OnDismiss();
    }
};
using Factory = std::unique_ptr<IToolModule> (*)();
std::unique_ptr<IToolModule> picker(), processes(), awake(), audio();
std::optional<std::string> clean(View mode, View text);
bool copyText(HWND owner, std::wstring_view text, std::optional<DWORD> expected = {}, CommandBus *bus = nullptr);
} // namespace coop::dev_inspector
