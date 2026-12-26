// Purpose: Desktop identities, layout geometry, workspace verification and nonactivating panels
// Entry: src/layout.h
// Layer: L4 window_gesture
// Thread: UI-Thread
// Ownership: domain private unless declared in register.h
// License: GPL-3.0
#pragma once
#include "input.h"
#include "alt_release.h"
#include <dwmapi.h>
#include <coop/ui_d2d/Acrylic.h>
#include <d2d1.h>
#include <dwrite.h>
#include <wrl/client.h>
#include <filesystem>
#include <string>
#include <vector>

namespace coop::window_gesture {
struct Target {
    HWND hwnd{};
    DWORD pid{};
    std::wstring image,cls,title;
    bool valid() const noexcept;
};
Target inspect(HWND);
std::vector<Target> candidates();
RECT workArea(HMONITOR monitor) noexcept;
RECT zone(RECT work,int columns,int rows,int index,bool wide=false) noexcept;
RECT snapSelection(RECT work,int columns,int rows,POINT p,bool ctrl,int& anchor,int radius,bool wide=false) noexcept;
bool correct(RECT expected,int show,RECT actual,int current,bool dragging) noexcept;
int showState(HWND w) noexcept;
bool place(const Target&,RECT,int show,bool snap=false);
struct Slot {
    Target target;
    RECT rect{},work{};
    int show{};
    DWORD launched{};
    foundation::UniqueHandle process{};
    FILETIME created{};
    ULONGLONG deadline{};
    unsigned checksLeft{2};
};
struct Workspace {
    std::vector<Slot> pending;
    ULONGLONG generation{};
    std::vector<Slot>* active{};
    void cancel() noexcept { ++generation; active=nullptr; pending.clear(); }
    bool abandon(HWND,bool moving) noexcept;
    DWORD nextDelay() const noexcept;
    bool save(const std::filesystem::path&,const std::vector<Target>&);
    bool restore(const std::filesystem::path&,const std::vector<Target>&,bool launchMissing=false);
    bool verify(HWND dragging);
};
struct Recent {
    struct Entry { HWND hwnd{}; DWORD pid{}; ULONGLONG time{}; };
    std::array<Entry,64> entries{};
    void record(HWND,DWORD,ULONGLONG) noexcept;
    void sort(std::vector<Target>&) const;
};
struct Overlay {
    Recent recent;
    int layout{};
    bool wide{};
    void setLayout(int index) noexcept;
    bool showChoices();
    bool page(int direction);
    POINT hoverOrigin{};
    bool hoverBlocked{};
    bool middleStroke{}, scriptStroke{};
    HBITMAP trailBitmap{};
    int capacityX{}, capacityY{};
    struct BeforeSnap { HWND hwnd{}; DWORD pid{}; SIZE size{}, snapped{}; };
    std::array<BeforeSnap,64> original{};
    size_t oldest{};
    bool snapTo(HWND, RECT);
    RECT dragStart{};
    void hover(POINT);
    bool closeSelected();
    static constexpr UINT kMsgAppearance = WM_APP + 31;
    ui_d2d::ThemeAccent accent{ui_d2d::ThemeAccent::Clay};
    ui_d2d::ThemeMode mode{ui_d2d::ThemeMode::Light};
    bool hasExplicitTheme{false};
    ui_d2d::AppearanceSubscription appearanceSub{};
    bool theme(std::string_view) noexcept;
    void syncAppearance() noexcept;
    HWND panel{};
    HWND trailPanel{};
    std::vector<POINT> trail{};
    bool trailActive{};
    FadeWake fadeWake;
    DWORD fadeFrame{};
    DWORD fadeStart{};
    BYTE trailAlpha=255;
    DWORD lastStrokeCode{};
    HTHUMBNAIL thumbnail{};
    LONG previewWidth{};
    std::vector<Target> list;
    size_t selected{};
    HWND moving{};
    RECT preview{}, work{};
    int columns=2,rows=1,anchor=-1;
    HMONITOR current{};
    bool topLatch{}, visible{};
    Microsoft::WRL::ComPtr<ID2D1Factory> d2dFactory;
    Microsoft::WRL::ComPtr<IDWriteFactory> dwriteFactory;
    Microsoft::WRL::ComPtr<ID2D1DCRenderTarget> dcTarget;
    ui_d2d::SvgIconCache iconCache;
    ui_d2d::PaperNoiseBrush noiseBrush;
    ~Overlay();
    bool ensureFactories() noexcept;
    void releaseThumbnail() noexcept;
    void updateThumbnail(RECT);
    void hide() noexcept;
    void cancel() noexcept;
    bool cycle(int direction,bool defer=false);
    bool accept();
    void drag(POINT,bool shift,bool control,bool conflict);
    bool drop();
    bool present(RECT,bool snap);
    void draw(HDC,RECT);
    void drawSnapLayered(RECT workArea);
    void trailBegin(POINT pt);
    void trailPoint(POINT pt, DWORD strokePath = 0);
    void trailEnd(bool fade=false) noexcept;
    void fadeTick() noexcept;
    void renderTrail() noexcept;
};
}
