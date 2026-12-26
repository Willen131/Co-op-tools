// Purpose: offline OCR, clipboard table and image translation evidence.
// Entry: ocr, translate.
// Scope: local PNGs and the release's disposable job folder.
// Thread: foreground controller polls the asynchronous result file.
// Ownership: no user document or remote translation credentials.
// Failure: reject partial, stale or unmatched output.
#include "suite_b.h"
#include "clipboard_guard.h"
namespace physical::first {
namespace {
Raster generate(bool table) {
    Raster r{table?1120u:440u,table?490u:160u,{}};
    r.pixels.resize(r.w*r.h);
    BITMAPINFO bmi{};
    auto& header=bmi.bmiHeader;
    header.biSize=sizeof(header);
    header.biWidth=LONG(r.w);
    header.biHeight=-LONG(r.h);
    header.biBitCount=32;
    header.biPlanes=1;
    auto dc=CreateCompatibleDC(nullptr);
    void* data{};
    auto image=CreateDIBSection(dc,&bmi,DIB_RGB_COLORS,&data,nullptr,0);
    auto font=CreateFontW(-47,0,0,0,FW_SEMIBOLD,FALSE,FALSE,FALSE,DEFAULT_CHARSET,0,0,ANTIALIASED_QUALITY,0,
                          L"Microsoft YaHei UI");
    bool ok=dc && image && font;
    if(ok) {
        auto prev=SelectObject(dc,image);
        auto old=SelectObject(dc,font);
        PatBlt(dc,0,0,int(r.w),int(r.h),WHITENESS);
        SetBkMode(dc,TRANSPARENT);
        SetTextColor(dc,RGB(0,0,0));
        auto label=[&](int x,int y,const wchar_t* text) {ok&=TextOutW(dc,x,y,text,int(wcslen(text)))!=0;};
        if(table) {
            label(52,18,L"这是离线测试");
            label(52,104,L"This is a local test");
            for(int i=0;i<4;++i) {
                int x=40+520*(i%2),y=210+122*(i/2);
                Rectangle(dc,x,y,x+520,y+122);
                const wchar_t* cells[]{L"ALPHA",L"BRAVO",L"DELTA",L"OMEGA"};
                label(x+36,y+24,cells[i]);
            }
        } else label(46,43,L"HELLO");
        GdiFlush();
        memcpy(r.pixels.data(),data,r.pixels.size()*4);
        SelectObject(dc,old);
        SelectObject(dc,prev);
    }
    if(font) DeleteObject(font);
    if(image) DeleteObject(image);
    if(dc) DeleteDC(dc);
    return ok?r:Raster{};
}
fs::path folder(Context& c,std::string id) {return c.release/L"data"/L"ocr"/L"jobs"/("job-"+id);}
J job(Context& c,WORD tool,std::string id,J args) {
    args["id"]=id;
    auto file=folder(c,id)/L"result.json";
    if(fs::exists(file) || !summon(c,tool,args.dump()) || !until(30000,[&]{return fs::is_regular_file(file);}) ||
       fs::file_size(file)>2097152) return J::object();
    std::ifstream in(file,std::ios::binary);
    auto result=J::parse(in,nullptr,false);
    return result.is_object()?result:J::object();
}
bool table_html(Context& c,const std::string& tsv) {
    auto fmt=RegisterClipboardFormatW(L"HTML Format");
    if(!fmt || tsv.empty() || !clipboard::lock()) return false;
    struct Release {~Release(){CloseClipboard();}} release;
    HWND owner=GetClipboardOwner();
    if((owner && !belongs(owner,c.host_pid)) || GetClipboardSequenceNumber()==clipboard::sequence) return false;
    auto html=GetClipboardData(fmt),plain=GetClipboardData(CF_UNICODETEXT);
    if(!html || !plain || GlobalSize(html)>1048576 || GlobalSize(plain)>1048576) return false;
    auto p=static_cast<const wchar_t*>(GlobalLock(plain));
    if(!p) return false;
    std::string text=utf8(std::wstring_view(p,wcsnlen_s(p,GlobalSize(plain)/2)));
    GlobalUnlock(plain);
    auto fragment=static_cast<const char*>(GlobalLock(html));
    if(!fragment) return false;
    std::string_view view(fragment,GlobalSize(html));
    bool match=text==tsv && view.find("<!--StartFragment--><table>")!=view.npos &&
        view.find("</table><!--EndFragment-->")!=view.npos;
    bool exact=match && view.find("<table><tr><td>ALPHA</td><td>BRAVO</td></tr>"
                                   "<tr><td>DELTA</td><td>OMEGA</td></tr></table>")!=view.npos;
    GlobalUnlock(html);
    if(!exact) return false;
    // The product destroys its transient message-only clipboard owner after publishing.
    if(owner) return adopt_clipboard(owner) && exact;
    if(!clipboard::armed || GetClipboardOwner()) return false;
    clipboard::owner=nullptr;
    clipboard::sequence=GetClipboardSequenceNumber();
    return clipboard::sequence && exact;
}
}
Result ocr(Fixtures& f) {
    auto& c=f.c;
    auto png=c.work/L"ocr.png";
    auto input=generate(true);
    if(!save_png(png,input) || !clipboard::unchanged()) return {false,"OCR fixture creation"};
    auto reply=job(c,12,"text-"+f.token,{{"image",name(png)},{"language","zh-CN"}});
    std::string text=reply.value("text","");
    std::erase(text,' ');
    std::erase(text,'\n');
    std::erase(text,'\r');
    bool en=text.find("Thisisalocaltest")!=text.npos;
    bool zh=text.find("这是离线测试")!=text.npos;
    input.pixels.erase(input.pixels.begin(),input.pixels.begin()+190*input.w);
    input.h-=190;
    auto grid=c.work/L"ocr-grid.png";
    if(!save_png(grid,input) || !clipboard::unchanged()) return {false,"OCR table fixture creation"};
    pump(120);
    auto cells=job(c,12,"table-"+f.token,{{"image",name(grid)},{"copyTable","tsv"},{"language","en-US"}});
    bool table=table_html(c,cells.value("tsv","")) && cells.value("status","")=="ok";
    return {reply.value("status","")=="ok" && en && zh && table,
        J{{"english",en},{"chinese",zh},{"cf_html",table},{"blocks",reply["blocks"].size()}}.dump()};
}
Result translate(Fixtures& f) {
    auto& c=f.c;
    auto png=c.work/L"hello.png";
    auto id="translate-"+f.token;
    auto src=generate(false);
    if(!save_png(png,src) || visible(c.host_pid,L"CoopTools.Pin") ||
       !fs::is_regular_file(c.release/L"data"/L"pure_offline.flag")) return {false,"offline fixture precondition"};
    SetCursorPos(c.rect.left+240,c.rect.top+160);
    J request={{"online",false},{"engines",{"glossary"}},{"glossary",{{"HELLO","你好"}}},
               {"language","en-US"},{"target","zh-CN"},{"image",name(png)},{"pin",true},
               {"x",c.rect.left+20},{"y",c.rect.top+80}};
    auto translated=job(c,13,id,request);
    HWND w{};
    bool pinned=until(3000,[&]{w=visible(c.host_pid,L"CoopTools.Pin");return topmost(w);});
    RECT r{};
    bool aligned=pinned && GetWindowRect(w,&r) && r.left==c.rect.left+20 && r.top==c.rect.top+80 &&
                 r.right-r.left==LONG(src.w) && r.bottom-r.top==LONG(src.h);
    close_window(w,c.host_pid);
    auto dst=read_png(folder(c,id)/L"translated.png");
    int changed=0;
    if(src.w==dst.w && src.h==dst.h)
        for(UINT y=0;y<src.h;++y) for(UINT x=0;x<src.w;++x) changed+=src.at(x,y)!=dst.at(x,y);
    bool mapped=translated.value("status","")=="ok" && translated.value("selected","")=="glossary" &&
        translated.value("overlay","")=="translated.png" && translated["translations"].dump().find("你好")!=std::string::npos;
    auto locked=job(c,13,"offline-"+f.token,{{"text","OFFLINE PROBE"},{"online",false},
        {"engines",{"google","deepl","web","index_translate"}}});
    int denied=0;
    for(auto& item:locked["translations"])
        denied+=item.value("error","")=="offline" && item["lines"].is_array() && item["lines"].empty();
    bool blocked=locked.value("status","")=="error" && locked["translations"].size()==4 && denied==4;
    // Exercise the pinned lock independently of online=false. Only a literal
    // loopback target is allowed, and the verifier never approves a consent dialog.
    auto probe=job(c,13,"lock-"+f.token,{{"text","LOCAL PROBE"},{"online",true},
        {"engines",{"openai"}},{"openaiEndpoint","https://127.0.0.1/v1"}});
    const auto& replies=probe["translations"];
    bool prevented=probe.value("status","")=="error" && replies.is_array() && replies.size()==1 &&
        replies[0].value("engine","")=="openai" && replies[0].value("error","")=="offline" &&
        replies[0].at("lines").is_array() && replies[0].at("lines").empty();
    return {mapped && changed>100 && aligned && blocked && prevented,
        J{{"translated",mapped},{"changed",changed},{"pin",pinned},{"one_to_one",aligned},
          {"offline_engines",denied},{"loopback_online_request_blocked",prevented}}.dump()};
}
}
