// Purpose: Per-request Lua state, memory and instruction quotas, transactional action whitelist
// Entry: src/sandbox.cpp
// Layer: L4 window_gesture
// Thread: UI-Thread
// Ownership: domain private unless declared in register.h
// License: GPL-3.0
#include "input.h"
#include <cstdlib>
extern "C" {
#include <lua.h>
#include <lauxlib.h>
#include <lualib.h>
}

namespace coop::window_gesture {
namespace {
struct Budget { size_t bytes{}; int ticks=100; Script output; };
void* allocate(void* context,void* block,size_t old,size_t size) noexcept {
    auto& b=*static_cast<Budget*>(context);
    if(!block) old=0;
    if(!size) { std::free(block); b.bytes-=old; return nullptr; }
    if(size>512*1024-(b.bytes-old)) return nullptr;
    void* fresh=std::realloc(block,size);
    if(fresh) b.bytes=b.bytes-old+size;
    return fresh;
}
Budget& state(lua_State* L) {
    void* ctx=nullptr;
    lua_getallocf(L,&ctx);
    return *static_cast<Budget*>(ctx);
}
void interrupt(lua_State* L,lua_Debug*) {
    if(--state(L).ticks<=0) luaL_error(L,"instruction budget exceeded");
}
int emit(lua_State* L) {
    auto& out=state(L).output;
    if(out.count==out.steps.size()) return luaL_error(L,"action budget exceeded");
    size_t n{};
    const char* key=luaL_checklstring(L,1,&n);
    std::string_view name(key,n);
    constexpr struct {std::string_view label; Action action;} allowed[]{
        {"topmost",{Op::Topmost}},{"opacity",{Op::Opacity}},{"maximize",{Op::Maximize}},
        {"minimize",{Op::Minimize}},{"close",{Op::Close}},{"copy",tap('C',MOD_CONTROL)},
        {"paste",tap('V',MOD_CONTROL)},{"undo",tap('Z',MOD_CONTROL)},{"select_all",tap('A',MOD_CONTROL)},
        {"left",tap(VK_LEFT)},{"right",tap(VK_RIGHT)},{"up",tap(VK_UP)},{"down",tap(VK_DOWN)},
        {"home",tap(VK_HOME)},{"end",tap(VK_END)},{"back",tap(VK_LEFT,MOD_ALT)},
        {"forward",tap(VK_RIGHT,MOD_ALT)},{"previous_tab",tap(VK_TAB,MOD_CONTROL|MOD_SHIFT)},
        {"next_tab",tap(VK_TAB,MOD_CONTROL)},{"volume_up",tap(VK_VOLUME_UP)},
        {"volume_down",tap(VK_VOLUME_DOWN)},{"play_pause",tap(VK_MEDIA_PLAY_PAUSE)}
    };
    for(auto v:allowed) if(v.label==name) { out.steps[out.count++]=v.action; return 0; }
    if(name=="text") {
        size_t bytes{};
        const char* text=luaL_checklstring(L,2,&bytes);
        if(!bytes || bytes>4096 || std::string_view(text,bytes).find('\0')!=std::string_view::npos)
            return luaL_error(L,"invalid text");
        int length=MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,text,static_cast<int>(bytes),
            out.text.data()+out.used,static_cast<int>(out.text.size()-out.used));
        if(!length || out.used==out.text.size()) return luaL_error(L,"text budget exceeded");
        out.steps[out.count++]={Op::Text,out.used,static_cast<DWORD>(length)};
        out.used+=length;
        return 0;
    }
    if(name=="shortcut") {
        size_t bytes{};
        const char* text=luaL_checklstring(L,2,&bytes);
        std::string_view chord(text,bytes);
        DWORD mods=0;
        if(chord.starts_with("ctrl+")) {mods|=MOD_CONTROL; chord.remove_prefix(5);}
        if(chord.starts_with("shift+")) {mods|=MOD_SHIFT; chord.remove_prefix(6);}
        if(mods && chord.size()==1 && chord.front()>='a' && chord.front()<='z') {
            out.steps[out.count++]=tap(DWORD(chord.front()-'a'+'A'),mods);
            return 0;
        }
    }
    return luaL_error(L,"action denied");
}
int setup(lua_State* L) {
    // No loader, coroutine, pcall, pattern matching, native modules or OS libraries.
    luaL_requiref(L,"_G",luaopen_base,1);
    lua_pop(L,1);
    for(auto field:{"load","loadfile","dofile","print","warn","pcall","xpcall","getmetatable",
                    "setmetatable","collectgarbage","rawset","rawget","_G"}) {
        lua_pushnil(L);
        lua_setglobal(L,field);
    }
    lua_newtable(L);
    lua_pushcfunction(L,emit);
    lua_setfield(L,-2,"action");
    lua_setglobal(L,"coop");
    return 0;
}
}
bool sandbox(std::string_view src,Script& result) noexcept {
    result={};
    if(src.empty() || src.size()>16384 || src.find('\0')!=src.npos) return false;
    Budget budget;
    auto L=lua_newstate(allocate,&budget
#if LUA_VERSION_NUM >= 505
        ,luaL_makeseed(nullptr)
#endif
    );
    if(!L) return false;
    lua_pushcfunction(L,setup);
    lua_sethook(L,interrupt,LUA_MASKCOUNT,1000);
    bool ok=lua_pcall(L,0,0,0)==LUA_OK &&
            luaL_loadbufferx(L,src.data(),src.size(),"gesture","t")==LUA_OK &&
            lua_pcall(L,0,0,0)==LUA_OK;
    lua_close(L);
    if(ok) result=budget.output;
    return ok;
}
}
