// Purpose: Validate Scroll PNG/DIB exports without touching the input station's clipboard.
// Entry: scroll_clip_test::privateClipboard.
// Thread: one worker on a newly minted desktop in the checked noninteractive station.
// Ownership: only the worker's HWND and exact nonzero sequence authorize reads or cleanup.
// Scope: test-side guard for the actual ClipboardImage::publish transaction.
// Failure: deny unverified metadata, preserve foreign data, release Win32 resources.
#pragma once
#include "../src/Stitch.h"
#include <objbase.h>
#include <array>
#include <iostream>
#include <stdexcept>
#include <string>
#include <thread>

namespace scroll_clip_test {
inline void require(bool value,const char* reason) {
    if(!value) throw std::runtime_error(reason);
}
template<class F> struct OnExit {F f; ~OnExit(){f();}};
template<class F> OnExit(F)->OnExit<F>;
inline bool nameOf(HANDLE h,wchar_t (&name)[256]) noexcept {
    DWORD bytes{};
    return h && GetUserObjectInformationW(h,UOI_NAME,name,sizeof(name),&bytes) &&
           bytes>=sizeof(wchar_t) && bytes<=sizeof(name) && bytes%sizeof(wchar_t)==0 &&
           name[bytes/sizeof(wchar_t)-1]==0 && name[0];
}
inline std::wstring objectName(HANDLE h) {
    wchar_t name[256]{};
    require(nameOf(h,name),"object_name");
    return name;
}
constexpr bool isolated(bool flagsKnown,bool visible,bool named,bool winsta0,bool original) {
    return flagsKnown && !visible && named && !winsta0 && !original;
}
static_assert(isolated(true,false,true,false,false) && !isolated(true,true,true,false,false) &&
              !isolated(false,false,true,false,false) && !isolated(true,false,false,false,false) &&
              !isolated(true,false,true,true,false) && !isolated(true,false,true,false,true));
inline bool verifiedStation(HWINSTA station,const std::wstring& expected,const std::wstring& original) noexcept {
    USEROBJECTFLAGS flags{};
    DWORD len{};
    wchar_t name[256]{};
    const bool known=station && GetUserObjectInformationW(station,UOI_FLAGS,&flags,sizeof(flags),&len);
    const bool named=nameOf(station,name) && name==expected;
    return isolated(known,(flags.dwFlags&WSF_VISIBLE)!=0,named,
                    _wcsicmp(name,L"WinSta0")==0,_wcsicmp(name,original.c_str())==0);
}
constexpr bool mayBootstrap(bool scope,bool first,bool hasOwner,DWORD error) {
    return scope && first && !hasOwner && error==ERROR_SUCCESS;
}
constexpr bool mayAccess(bool scope,bool sameOwner,DWORD issued,DWORD current) {
    return scope && sameOwner && issued && issued==current;
}
static_assert(mayBootstrap(true,true,false,0) && !mayBootstrap(false,true,false,0) &&
              !mayBootstrap(true,false,false,0) && !mayBootstrap(true,true,true,0) &&
              !mayBootstrap(true,true,false,ERROR_ACCESS_DENIED));
static_assert(mayAccess(true,true,4,4) && !mayAccess(false,true,4,4) && !mayAccess(true,false,4,4) &&
              !mayAccess(true,true,4,5) && !mayAccess(true,true,0,0));

struct Fixture final : coop::capture_scroll::ClipboardPublishGuard {
    const HWND owner;
    const DWORD pid;
    const std::wstring& station;
    const std::wstring& original;
    const std::wstring& desktop;
    DWORD sequence=0;
    bool first=true, sealed=false;
    const coop::capture_scroll::ClipboardImage* source=nullptr;
    std::array<UINT,3> formats{};
    std::array<HGLOBAL,3> originals{};
    unsigned proofMask=0;
    Fixture(HWND h,DWORD p,const std::wstring& s,const std::wstring& o,const std::wstring& d)
        : owner(h),pid(p),station(s),original(o),desktop(d) {}
    bool scope() const noexcept {
        const DWORD tid=GetCurrentThreadId();
        DWORD p{};
        wchar_t desk[256]{};
        return owner && GetCurrentProcessId()==pid && GetWindowThreadProcessId(owner,&p)==tid && p==pid &&
               verifiedStation(GetProcessWindowStation(),station,original) &&
               nameOf(GetThreadDesktop(tid),desk) && desk==desktop;
    }
    bool locked() const noexcept {return scope() && GetOpenClipboardWindow()==owner;}
    void expect(const coop::capture_scroll::ClipboardImage& clip) {
        require(first && !source && scope(),"expect_scope");
        formats={RegisterClipboardFormatW(L"PNG"),CF_DIBV5,CF_DIB};
        originals={clip.png,clip.v5,clip.dib};
        require(formats[0] && originals[0] && originals[1] && originals[2],"expect_handles");
        source=&clip;
    }
    bool mayReplaceLocked(HWND writer) noexcept override {
        // Never inspect old bytes. An unknown owner is distinct from a known absent owner.
        const bool proven=source && writer==owner && locked();
        if(!proven) return false;
        SetLastError(ERROR_SUCCESS);
        const HWND previous=GetClipboardOwner();
        const DWORD error=GetLastError();
        const bool allow=mayBootstrap(proven,first,previous!=nullptr,error);
        first=false;
        return allow;
    }
    bool ownWindowLocked() const noexcept {
        return locked() && GetClipboardOwner()==owner;
    }
    HANDLE exactHandleLocked(size_t slot,DWORD snapshot) const noexcept {
        // Only query an explicitly published format after authenticating its live writer.
        if(slot>=formats.size() || !originals[slot] || !ownWindowLocked() ||
           !snapshot || GetClipboardSequenceNumber()!=snapshot) return nullptr;
        const auto h=GetClipboardData(formats[slot]);
        return h==originals[slot] && ownWindowLocked() && GetClipboardSequenceNumber()==snapshot?h:nullptr;
    }
    bool matchesHandlesLocked(unsigned mask,DWORD snapshot) const noexcept {
        if(!mask || !ownWindowLocked() || !snapshot || GetClipboardSequenceNumber()!=snapshot) return false;
        for(size_t i=0;i<originals.size();++i)
            if((mask&(1u<<i)) && !exactHandleLocked(i,snapshot)) return false;
        return true;
    }
    bool recordLocked(HWND writer) noexcept override {
        if(writer!=owner || first || !source || !ownWindowLocked()) return false;
        // The real publisher nulls each source handle only after successful SetClipboardData.
        const unsigned successfulMask=(source->png?0u:1u)|(source->v5?0u:2u)|(source->dib?0u:4u);
        const DWORD snapshot=GetClipboardSequenceNumber();
        if(!successfulMask || !snapshot) return false;
        for(size_t i=0;i<originals.size();++i) {
            if((successfulMask&(1u<<i)) && !exactHandleLocked(i,snapshot)) {
                std::cerr<<"scroll_fixture reject=record_handle slot="<<i<<"\n";
                return false;
            }
        }
        proofMask=successfulMask;
        sequence=snapshot;
        std::cerr<<"scroll_fixture stage=publish_record sequence="<<sequence<<" explicit_mask="<<proofMask<<"\n";
        return proofMask==7;
    }
    bool sealLocked() noexcept {
        // Windows may add synthesized bitmap formats on CloseClipboard.
        // One re-seal only, based on all three exact original handles and the
        // same live writer. Never adopt a new publisher or partial transaction.
        if(sealed || !sequence || proofMask!=7 || !ownWindowLocked()) return false;
        const DWORD snapshot=GetClipboardSequenceNumber();
        std::cerr<<"scroll_fixture stage=final_seal before="<<sequence<<" after="<<snapshot<<"\n";
        if(!matchesHandlesLocked(proofMask,snapshot)) return false;
        sequence=snapshot;
        sealed=true;
        return true;
    }
    bool ownLocked() const noexcept {
        if(!locked()) return false;
        return mayAccess(true,GetClipboardOwner()==owner,sequence,GetClipboardSequenceNumber());
    }
    HANDLE dataLocked(UINT format) const {
        require(sealed && ownLocked(),"read_lease");
        for(size_t i=0;i<formats.size();++i) {
            if(formats[i]==format) {
                const auto h=exactHandleLocked(i,sequence);
                require(h!=nullptr,"read_handle");
                return h;
            }
        }
        require(false,"read_unpublished_format");
        return nullptr;
    }
    template<class F> void read(F body) {
        require(scope() && OpenClipboard(owner),"open_read");
        bool closed=false;
        {
            OnExit close{[&]{closed=CloseClipboard()!=FALSE;}};
            require(sealLocked(),"final_seal");
            require(ownLocked(),"read_lease");
            body();
            require(ownLocked(),"read_drift");
        }
        require(closed,"close_read");
    }
    bool cleanup() const noexcept {
        if(!scope() || !OpenClipboard(owner)) return false;
        bool ok=ownLocked() && matchesHandlesLocked(proofMask,sequence) && EmptyClipboard();
        if(ok) {
            SetLastError(ERROR_SUCCESS);
            const int remaining=CountClipboardFormats();
            const DWORD err=GetLastError();
            ok=remaining==0 && err==ERROR_SUCCESS && GetClipboardOwner()==owner;
        }
        const bool closed=CloseClipboard()!=FALSE;
        return ok && closed;
    }
};

struct DesktopProbe {const wchar_t* wanted; bool present=false;};
inline BOOL CALLBACK checkDesktop(LPWSTR found,LPARAM context) {
    auto& probe=*reinterpret_cast<DesktopProbe*>(context);
    if(_wcsicmp(probe.wanted,found)==0) probe.present=true;
    return TRUE;
}
template<class F> bool privateClipboard(F test) {
    bool ok=true;
    try {
        const auto original=GetProcessWindowStation();
        const auto origName=objectName(original);
        HWINSTA station=CreateWindowStationW(nullptr,CWF_CREATE_ONLY,WINSTA_ALL_ACCESS,nullptr);
        if(!station && GetLastError()==ERROR_ALREADY_EXISTS)
            station=CreateWindowStationW(nullptr,0,WINSTA_ALL_ACCESS,nullptr);
        require(station!=nullptr,"create_station");
        OnExit closeStation{[&]{if(!CloseWindowStation(station)) ok=false;}};
        HDESK desk{};
        OnExit closeDesk{[&]{if(desk && !CloseDesktop(desk)) ok=false;}};
        const auto stationName=objectName(station);
        require(verifiedStation(station,stationName,origName),"unsafe_station");
        require(SetProcessWindowStation(station)!=FALSE,"bind_station");
        OnExit restore{[&]{
            wchar_t name[256]{};
            if(!SetProcessWindowStation(original) || !nameOf(GetProcessWindowStation(),name) || name!=origName)
                ok=false;
        }};
        const auto pid=GetCurrentProcessId();
        GUID guid{};
        wchar_t suffix[40]{};
        require(SUCCEEDED(CoCreateGuid(&guid)) && StringFromGUID2(guid,suffix,40)>0,"nonce");
        const auto deskName=L"CoopScroll-"+std::to_wstring(pid)+L"-"+suffix;
        DesktopProbe probe{deskName.c_str()};
        require(EnumDesktopsW(station,checkDesktop,reinterpret_cast<LPARAM>(&probe)) && !probe.present,"desktop_exists_or_unknown");
        SetLastError(ERROR_SUCCESS);
        desk=CreateDesktopW(deskName.c_str(),nullptr,nullptr,0,GENERIC_ALL,nullptr);
        const DWORD createError=GetLastError();
        require(desk!=nullptr,"create_desktop");
        require(createError!=ERROR_ALREADY_EXISTS && objectName(desk)==deskName,"desktop_identity");
        std::thread([&] {
            try {
                require(SetThreadDesktop(desk) && objectName(GetThreadDesktop(GetCurrentThreadId()))==deskName,"bind_desktop");
                const auto owner=CreateWindowExW(0,L"STATIC",L"",0,0,0,0,0,HWND_MESSAGE,nullptr,nullptr,nullptr);
                require(owner!=nullptr,"owner_window");
                OnExit destroy{[&]{if(!DestroyWindow(owner)) ok=false;}};
                Fixture fixture{owner,pid,stationName,origName,deskName};
                OnExit clean{[&]{if(fixture.sequence && !fixture.cleanup()) ok=false;}};
                require(fixture.scope(),"initial_scope");
                test(fixture);
                require(fixture.sequence!=0,"missing_publication");
            } catch(const std::exception& e) {
                std::cerr<<"scroll_fixture reject="<<e.what()<<"\n";
                ok=false;
            }
        }).join();
    } catch(const std::exception& e) {
        std::cerr<<"scroll_fixture reject="<<e.what()<<"\n";
        ok=false;
    }
    return ok;
}
} // namespace scroll_clip_test
