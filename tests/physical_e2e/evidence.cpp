// Purpose: persist measured values and verify mandatory suite coverage.
// Entry: Context::record, publish, self_test.
// Scope: unique run directory and synthetic in-memory test data.
// Thread: controller only.
// Ownership: no screenshots or clipboard strings are stored.
// Failure: missing IDs, duplicate verdicts and report errors fail.
#include "checkerboard.h"
#include "release_session.h"
#include <nlohmann/json.hpp>
#include <map>
#include <fstream>
#include <iostream>

namespace physical {
std::string utf8(std::wstring_view text) {
    if (text.empty()) return {};
    auto n=WideCharToMultiByte(CP_UTF8,WC_ERR_INVALID_CHARS,text.data(),int(text.size()),nullptr,0,nullptr,nullptr);
    std::string bytes(n,0);
    require(n && WideCharToMultiByte(CP_UTF8,WC_ERR_INVALID_CHARS,text.data(),int(text.size()),
                                    bytes.data(),n,nullptr,nullptr)==n,"UTF-8 conversion");
    return bytes;
}
void Context::record(std::string id,bool pass,std::string detail) {
    if(inputFailed.exchange(false)) {
        pass=false;
        detail=nlohmann::json{{"input_receipt",false},{"observation",detail}}.dump();
    }
    if(id.starts_with("B")) std::cerr<<id<<" pass="<<pass<<" "<<detail<<std::endl;
    events.push_back({std::move(id),pass,std::move(detail)});
}
namespace {
std::vector<std::string> required(bool pagesOnly=false) {
    std::vector<std::string> keys{"shutdown","clipboard","processes","dumps","key_release"};
    if(pagesOnly) keys.push_back("pages.health");
    else keys.insert(keys.end(),{"A","C","C.burst","C.burst.health","B18.edge_volume","B32.endpoint","B32.mic"});
    for (int i=1;i<=100;++i) {
        if(!pagesOnly) keys.push_back("A."+std::to_string(i));
        keys.push_back("C.pages."+std::to_string(i));
    }
    if(!pagesOnly) for (int i=1;i<=32;++i) keys.push_back((i<10?"B0":"B")+std::to_string(i));
    for (auto role:{"cli","host","shell","viewer","guard","service"})
        keys.push_back(std::string("fingerprint.")+role);
    return keys;
}
bool complete(const Context& c,bool pagesOnly=false) {
    std::map<std::string,int> seen;
    for (auto& e:c.events) {
        if (!e.pass) return false;
        ++seen[e.id];
    }
    for (auto& id:required(pagesOnly)) if (seen[id]!=1) return false;
    return true;
}
void output(const fs::path& path,const std::string& body) {
    auto h=take(CreateFileW(path.c_str(),GENERIC_WRITE,0,nullptr,CREATE_NEW,0,nullptr));
    DWORD written{};
    require(WriteFile(h.get(),body.data(),DWORD(body.size()),&written,nullptr) && written==body.size(),
            "evidence write");
}
}

bool publish(const Context& c,bool pagesOnly) {
    using J=nlohmann::json;
    bool pass=complete(c,pagesOnly);
    J events=J::array();
    std::string md=std::string(pagesOnly?"# GPUI pages only — ":"# Physical E2E — ")+(pass?"PASS":"FAIL")+"\n";
    for (auto& e:c.events) {
        auto detail=J::parse(e.detail,nullptr,false);
        if (detail.is_discarded()) detail=e.detail;
        events.push_back({{"id",e.id},{"pass",e.pass},{"detail",detail}});
        md+="\n## "+e.id+(e.pass?" PASS":" FAIL")+"\n\n~~~json\n"+detail.dump()+"\n~~~\n";
    }
    check_tree(c.work);
    output(c.work/(pagesOnly?L"pages.md":L"physical.md"),md);
    output(c.work/(pagesOnly?L"pages.json":L"physical.json"),
        J{{"scope",pagesOnly?"pages-only":"full"},{"pass",pass},
          {"events",events},{"required",required(pagesOnly)}}.dump(2));
    return pass;
}

bool capture_self_test() {
    using namespace checker;
    BITMAPINFOHEADER h{};
    h.biSize=sizeof(h);
    h.biWidth=width;
    h.biHeight=height;
    h.biPlanes=1;
    h.biBitCount=32;
    std::vector<BYTE> bytes(sizeof(h)+width*height*4);
    std::memcpy(bytes.data(),&h,sizeof(h));
    for (int y=0;y<height;++y) for (int x=0;x<width;++x) {
        auto c=colors[(x>=width/2)+(y<height/2)*2];
        auto p=bytes.data()+sizeof(h)+4*(y*width+x);
        p[0]=GetBValue(c);
        p[1]=GetGValue(c);
        p[2]=GetRValue(c);
    }
    auto valid=decode(bytes.data(),bytes.size());
    if (!valid.ok() || valid.checked!=width*height || decode(bytes.data(),bytes.size()-1).ok()) return false;
    bytes[sizeof(h)]^=1;
    if (decode(bytes.data(),bytes.size()).wrong!=1) return false;
    std::fill(bytes.begin()+sizeof(h),bytes.end(),BYTE{});
    if (decode(bytes.data(),bytes.size()).black!=width*height) return false;
    Context pages;
    for (auto id:required(true)) pages.record(id,true,"");
    if (!complete(pages,true) || complete(pages)) return false;
    Context c;
    if (complete(c)) return false;
    for (auto id:required()) c.record(id,true,"");
    if (!complete(c)) return false;
    c.record("A",true,"");
    return !complete(c);
}
}
