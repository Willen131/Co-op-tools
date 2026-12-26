// Purpose: validate pin composition, wheel scale and tiling by screen metrics.
// Entry: pin, groups.
// Scope: clipboard-generated test cards only.
// Thread: foreground controller.
// Ownership: close each newly observed host pin.
// Failure: stale windows, missing color or unchanged geometry fail.
#include "suite_b.h"
#include "clipboard_guard.h"
namespace physical::first {
namespace {
constexpr wchar_t cls[]=L"CoopTools.Pin";
bool publish(Context& c,bool text) {
    constexpr wchar_t word[]=L"#2385C1";
    constexpr int width=240,height=160;
    constexpr size_t bytes=sizeof(BITMAPINFOHEADER)+4*width*height;
    auto mem=GlobalAlloc(GHND,text?sizeof(word):bytes);
    void* raw=mem?GlobalLock(mem):nullptr;
    if(!raw) {if(mem) GlobalFree(mem);return false;}
    if(text) memcpy(raw,word,sizeof(word));
    else {
        auto info=static_cast<BITMAPINFOHEADER*>(raw);
        info->biSize=sizeof(*info);
        info->biWidth=width;
        info->biHeight=height;
        info->biPlanes=1;
        info->biBitCount=32;
        DWORD pixels[]{0xff2385c1,0xffe9c46a,0xff2a9d8f,0xffe63946};
        auto data=reinterpret_cast<DWORD*>(info+1);
        for(int y=0;y<height;++y) for(int x=0;x<width;++x)
            data[(height-y-1)*width+x]=pixels[(x>=120)+2*(y>=80)];
    }
    GlobalUnlock(mem);
    if(!until(500,[&]{return OpenClipboard(c.target)!=FALSE;})) {GlobalFree(mem);return false;}
    bool set=clipboard::matches() && EmptyClipboard() && SetClipboardData(text?CF_UNICODETEXT:CF_DIB,mem);
    if(!set) GlobalFree(mem);
    return finish_fixture(c.target,text?CF_UNICODETEXT:CF_DIB,set?mem:nullptr);
}
struct Cards {
    Context& c;
    HWND image{},text{};
    ~Cards() { close_window(text,c.host_pid);close_window(image,c.host_pid); }
    bool open(bool label) {
        auto& h=label?text:image;
        auto r=c.rect;
        SetForegroundWindow(c.target);
        if(!SetCursorPos(r.left+240,r.top+160) || !publish(c,label) || !key(VK_F3)) return false;
        if(!until(2400,[&]{
            for(HWND w=nullptr;(w=FindWindowExW(nullptr,w,cls,nullptr));)
                if(w!=image && belongs(w,c.host_pid) && topmost(w)) {h=w;return true;}
            return false;
        })) return false;
        // Park beyond both pins. A scaled first pin can cover the original
        // checkerboard corner and keep its hover strip alive over the text pin.
        RECT pin{},prior{};
        if(!GetWindowRect(h,&pin) || (label && !GetWindowRect(image,&prior))) return false;
        const auto sx=GetSystemMetrics(SM_CXSCREEN),sy=GetSystemMetrics(SM_CYSCREEN);
        bool parked=false;
        for(POINT p:{POINT{20,20},POINT{sx-20,20},POINT{20,sy-20},POINT{sx-20,sy-20}}) {
            if(PtInRect(&pin,p) || PtInRect(&prior,p)) continue;
            if(input_desktop() && SetCursorPos(p.x,p.y)) { parked=true; break; }
        }
        if(!parked || !until(2000,[&]{return !visible(c.host_pid,L"CoopTools.Pin.Hover");})) return false;
        pump(350);
        return topmost(h) && (GetWindowLongPtrW(h,GWL_EXSTYLE)&WS_EX_LAYERED);
    }
};
COLORREF pixel(HWND h,RECT r,int x,int y) {
    POINT p{r.left+x,r.top+y};
    if(WindowFromPoint(p)!=h) return CLR_INVALID;
    HDC dc=GetDC(nullptr);
    auto color=dc?GetPixel(dc,p.x,p.y):CLR_INVALID;
    if(dc) ReleaseDC(nullptr,dc);
    return color;
}
bool blend(COLORREF sample) {
    if(sample==CLR_INVALID) return false;
    for(int shift:{0,8,16}) {
        auto channel=[&](DWORD v){return int((v>>shift)&255);};
        if(abs(channel(sample)*10-9*channel(colors[3])-channel(colors[0]))>20) return false;
    }
    return true;
}
}
Result pin(Fixtures& f) {
    Cards cards{f.c};
    if(visible(f.c.host_pid,cls) || !cards.open(false)) return {false,"no fresh image pin"};
    auto w=cards.image;
    RECT a{},b{};
    int matched=0;
    if(!GetWindowRect(w,&a)) return {false,"image geometry"};
    for(int i=0;i<4;++i) matched+=pixel(w,a,60+120*(i%2),40+80*(i/2))==colors[3-i];
    LPARAM pos=MAKELPARAM(a.left+120,a.top+80);
    if(!PostMessageW(w,WM_MOUSEWHEEL,MAKEWPARAM(0,120),pos)) return {false,"wheel"};
    pump(470);
    GetWindowRect(w,&b);
    int width=b.right-b.left,height=b.bottom-b.top;
    bool scaled=abs(width-269)<=1 && abs(height-179)<=1 && width>a.right-a.left && height>a.bottom-a.top;
    auto before=pixel(w,b,60,40);
    if(!PostMessageW(w,WM_MOUSEWHEEL,MAKEWPARAM(MK_CONTROL,-120),pos)) return {false,"Ctrl+wheel"};
    pump(270);
    auto after=pixel(w,b,60,40);
    bool faded=before==colors[3] && after!=before && blend(after);
    // The opacity toast and the hover strip both occupy screen pixels.
    // Remove neither: wait for the actual surfaces to leave before sampling.
    RECT t{};
    bool card=cards.open(true) && until(3500,[&]{
        return !visible(f.c.host_pid,L"CoopTools_AcrylicToastHud_v1") &&
            !visible(f.c.host_pid,L"CoopTools.Pin.Hover") && GetWindowRect(cards.text,&t) &&
            t.right-t.left==336 && t.bottom-t.top==208 &&
            pixel(cards.text,t,168,76)==colors[3] && pixel(cards.text,t,12,140)==RGB(248,250,252);
    });
    int glyphs=0;
    if(card) for(int x=20;x<154;x+=2) for(int y=154;y<=187;y+=2) {
        auto value=pixel(cards.text,t,x,y);
        if(value!=CLR_INVALID && GetRValue(value)<100) ++glyphs;
    }
    return {matched==4 && scaled && faded && card && glyphs>30,
        J{{"matched",matched},{"width",width},{"height",height},{"alpha_before_pixel",before},
          {"alpha_after_pixel",after},{"faded",faded},{"text_glyph_samples",glyphs},{"text_card",card},
          {"text_size",{t.right-t.left,t.bottom-t.top}}}.dump()};
}
Result groups(Fixtures& f) {
    Cards cards{f.c};
    if(visible(f.c.host_pid,cls) || !cards.open(false) || !cards.open(true)) return {false,"two pins required"};
    RECT a{},b{},cut{};
    if(!GetWindowRect(cards.image,&a) || !GetWindowRect(cards.text,&b) || !IntersectRect(&cut,&a,&b))
        return {false,"expected initially overlapping pair"};
    RECT x{},y{};
    bool separated=summon(f.c,11,"tile all") && until(2200,[&]{
        return topmost(cards.image) && topmost(cards.text) && GetWindowRect(cards.image,&x) &&
            GetWindowRect(cards.text,&y) && !IntersectRect(&cut,&x,&y) && !EqualRect(&a,&x) && !EqualRect(&b,&y);
    });
    bool aligned=abs(x.top+x.bottom-y.top-y.bottom)<=2 || abs(x.left+x.right-y.left-y.right)<=2;
    return {separated && aligned,
            J{{"first",{x.left,x.top,x.right,x.bottom}},{"second",{y.left,y.top,y.right,y.bottom}},
              {"aligned",aligned},{"separated",separated}}.dump()};
}
}
