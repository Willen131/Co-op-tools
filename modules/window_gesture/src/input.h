// Purpose: Fixed-size input policy, actions and bounded Lua output
// Entry: src/input.h
// Layer: L4 window_gesture
// Thread: Hook-NoAlloc and UI tests
// Ownership: domain private unless declared in register.h
// License: GPL-3.0
#pragma once
#include <coop/platform_win.h>
#include <array>
#include <span>
#include <string_view>

namespace coop::window_gesture {
using platform_win::InputEvent;
enum Mode : unsigned { Mouse=1, Keys=2, Switch=4, Snap=8 };
enum class Op : DWORD {
    None, Tap, Replay, Maximize, Minimize, Light, AppVolume, Next, Prev, Accept, Cancel,
    Snip, Translate, Stroke, Reset, Trail, Topmost, Opacity, Close, Text, MasterVolume, Layout, DeleteWindow, TrailEnd, Panel, PageNext, PagePrev
};
struct KeyBindingInfo {
    const char* key;
    const char* target;
    bool codeOnly;
};
[[nodiscard]] std::span<const KeyBindingInfo> capsBindings() noexcept;
struct Action {
    Op op{};
    DWORD key{}, mods{};
    constexpr explicit operator bool() const { return op!=Op::None; }
};
constexpr Action tap(DWORD key, DWORD mods=0) {return {Op::Tap,key,mods};}
struct Decision {
    bool eat{};
    Action action{};
    bool maskAltMenu{};
};
struct Scope {
    bool bypass{}, professional{}, code{}, dragging{};
    RECT monitor{};
    UINT dpi=96;
};
bool professional(std::wstring_view name) noexcept;
Scope classify(std::wstring_view name, bool fullscreen) noexcept;
bool nativeSwitcher(std::wstring_view cls) noexcept;
constexpr DWORD code(std::string_view text) {
    DWORD value=0;
    if(text.empty() || text.size()>8) return 0;
    for(char c:text) {
        auto pos=std::string_view("R3D1L7U9").find(c);
        if(pos==text.npos) return 0;
        value=(value<<4)|static_cast<DWORD>(pos+1);
    }
    return value;
}
Action stroke(DWORD path) noexcept;
struct Filter {
    bool caps{}, used{}, shift{}, switching{}, tab{}, escape{};
    unsigned altMask{}, shiftMask{};
    std::array<bool,256> held{};
    std::array<BYTE,256> targets{};
    bool cancelRight{};
    int snapWheel{}, pageWheel{};
    double armLength{};
    POINT anchor{}, leftStart{};
    bool left{}, moved{}, chord{}, cancelled{};
    DWORD trigger{}, paired{}, path{}, last{}, lastLength{};
    int wheel{};
    Action wheelAction{};
    Decision key(const InputEvent&, Scope, unsigned modes) noexcept;
    Decision mouse(const InputEvent&, Scope) noexcept;
    Decision feed(const InputEvent&, Scope, unsigned modes) noexcept;
};
struct Script {
    std::array<Action,16> steps{};
    size_t count{};
    std::array<wchar_t,1024> text{};
    DWORD used{};
};
bool sandbox(std::string_view, Script&) noexcept;
}
