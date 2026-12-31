// Purpose: Verify packed-DIB decoding and projection across two isolated processes.
// Entry: checkPackedDibs, checkCrossProcessImages and readPinImageFixture.
// Scope: fresh private desktop and leased fixtures on a possibly shared noninteractive station.
// Thread: station-owned test UI thread; no physical input.
// Ownership: Win32 owns each published handle; the parent waits for its reader.
// Failure: invalid data yields no frame; any ownership or colour mismatch fails.
#pragma once
#include "../src/ClipboardDib.h"
#include <charconv>

namespace pin_image_test {
inline std::vector<BYTE> block(LONG height, WORD bits, DWORD compression, DWORD head,
                               std::vector<BYTE> pixels, std::array<DWORD,4> masks={}) {
    const DWORD extra=head==40 && compression==BI_BITFIELDS?12u:0u;
    std::vector<BYTE> bytes(head+extra,0);
    BITMAPINFOHEADER info{};
    info.biSize=head; info.biWidth=1; info.biHeight=height; info.biPlanes=1;
    info.biBitCount=bits; info.biCompression=compression;
    memcpy(bytes.data(),&info,sizeof(info));
    if(compression==BI_BITFIELDS) memcpy(bytes.data()+40,masks.data(),head>=56?16:12);
    if(head>=108) {
        const DWORD srgb=LCS_sRGB;
        memcpy(bytes.data()+56,&srgb,sizeof(srgb));
    }
    bytes.insert(bytes.end(),pixels.begin(),pixels.end());
    return bytes;
}

inline void checkPackedDibs() {
    const std::vector<DWORD> opaque{0xff112233,0xff445566};
    const auto bottom=block(2,24,BI_RGB,40,{0x66,0x55,0x44,0,0x33,0x22,0x11,0});
    CHECK(clipboard_dib::decode(bottom).frames.at(0).pixels==opaque);
    const auto top=block(-2,32,BI_RGB,40,{0x33,0x22,0x11,0xa5,0x66,0x55,0x44,0x5a});
    CHECK(clipboard_dib::decode(top).frames.at(0).pixels==opaque); // BGRX unused bits are not alpha
    const auto v5=block(-2,32,BI_BITFIELDS,124,{0x11,0x22,0x33,0x71,0x44,0x55,0x66,0},
        {0xff,0xff00,0xff0000,0xff000000});
    CHECK(clipboard_dib::decode(v5).frames.at(0).pixels==std::vector<DWORD>({0x71112233,0x00445566}));
    const auto table=block(-1,32,BI_BITFIELDS,40,{0xff,0x03,0x00,0x00},
        {0x3ff,0xffc00,0x3ff00000,0});
    CHECK(clipboard_dib::decode(table).frames.at(0).pixels.at(0)==0xffff0000);
    auto bad=bottom;
    bad.pop_back();
    CHECK(clipboard_dib::decode(bad).frames.empty());
    bad=v5; bad[44]=0xff;
    CHECK(clipboard_dib::decode(bad).frames.empty()); // green overlaps red
    bad=v5; bad[40]=0xf5;
    CHECK(clipboard_dib::decode(bad).frames.empty()); // disjoint red bits
    bad=bottom; memset(bad.data()+32,0xff,4);
    CHECK(clipboard_dib::decode(bad).frames.empty()); // oversized optimization palette
    bad=bottom; const LONG extreme=LONG_MIN; memcpy(bad.data()+8,&extreme,4);
    CHECK(clipboard_dib::decode(bad).frames.empty());
}

// Emit only fixed stage/reason labels and the immediately captured Win32 error.
inline thread_local bool fixtureLocked=false;
[[noreturn]] inline void reject(const char* stage,const char* reason,DWORD error=0) {
    if(fixtureLocked) {
        fixtureLocked=false;
        if(!CloseClipboard()) {
            const auto closeError=GetLastError();
            std::cerr<<"pin_fixture stage="<<stage<<" reason=reject_close WinError="<<closeError<<"\n";
        }
    }
    std::cerr<<"pin_fixture stage="<<stage<<" reason="<<reason<<" WinError="<<error<<"\n";
    std::exit(1);
}
#define PIN_CHECK(stage,reason,...) do { SetLastError(ERROR_SUCCESS); \
    if(!(__VA_ARGS__)) pin_image_test::reject(stage,reason,GetLastError()); } while(0)
inline std::wstring objectName(HANDLE object) {
    wchar_t name[256]{};
    DWORD copied{};
    if(!GetUserObjectInformationW(object,UOI_NAME,name,sizeof(name),&copied))
        reject("scope","name_query",GetLastError());
    if(!name[0]) reject("scope","empty_name");
    return name;
}
inline std::wstring desktopPrefix(DWORD pid) {
    return L"CoopPinImageTest-"+std::to_wstring(pid)+L"-";
}
inline bool noninteractiveStation(HWINSTA station) {
    USEROBJECTFLAGS flags{};
    DWORD size{};
    if(!station) return false;
    if(!GetUserObjectInformationW(station,UOI_FLAGS,&flags,sizeof(flags),&size))
        reject("scope","station_flags",GetLastError());
    return !(flags.dwFlags&WSF_VISIBLE) && _wcsicmp(objectName(station).c_str(),L"WinSta0")!=0;
}
inline std::wstring currentScope() {
    return objectName(GetProcessWindowStation())+L"\\"+
        objectName(GetThreadDesktop(GetCurrentThreadId()));
}
inline bool privateStation(DWORD pid) {
    return pid && noninteractiveStation(GetProcessWindowStation()) &&
        objectName(GetThreadDesktop(GetCurrentThreadId())).starts_with(desktopPrefix(pid));
}
template<class T=DWORD> inline T number(const char* text) {
    const std::string_view s(text);
    T value{};
    const auto [end,ec]=std::from_chars(s.data(),s.data()+s.size(),value);
    return ec==std::errc{} && end==s.data()+s.size()?value:0;
}
inline int readPinImageFixture(int argc,char** argv) {
    if(argc!=6) reject("reader","arguments");
    const DWORD parent=number(argv[2]), format=number(argv[3]);
    if((format!=CF_DIB && format!=CF_DIBV5 && format!=CF_BITMAP) || !privateStation(parent)) reject("reader","scope_or_format");
    STARTUPINFOW si{};
    si.cb=sizeof(si);
    GetStartupInfoW(&si);
    if(!si.lpDesktop || currentScope()!=si.lpDesktop) reject("reader","desktop_identity");
    const ClipboardLease receipt{reinterpret_cast<HWND>(number<UINT_PTR>(argv[4])),
        parent,number(argv[5])};
    const auto img=Image::clipboard(&receipt);
    const DWORD expected=format==CF_DIB?0xff112233:format==CF_DIBV5?0x31445566:0xff7799bb;
    if(img.w!=1 || img.h!=1 || img.frames.size()!=1 || img.frames.front().pixels!=std::vector<DWORD>{expected})
        reject("reader","image_mismatch");
    if(GetClipboardSequenceNumber()!=receipt.sequence) reject("reader","sequence_drift");
    return 0;
}

inline void publish(UINT fmt,const std::vector<BYTE>& bytes) {
    auto block=GlobalAlloc(GHND,bytes.size());
    if(!block) reject("write","alloc",GetLastError());
    auto data=GlobalLock(block);
    if(!data) reject("write","global_lock",GetLastError());
    memcpy(data,bytes.data(),bytes.size());
    GlobalUnlock(block);
    PIN_CHECK("write","publish",SetClipboardData(fmt,block));
}

// The operation, not a zero/missing sequence, selects authorization. Only
// the first write may initialize an ownerless share; a failed lease never does.
enum class ClipAccess {InitialWrite,Owned,Reject};
constexpr ClipAccess clipAccess(bool first,bool writing) {
    return first?(writing?ClipAccess::InitialWrite:ClipAccess::Reject):ClipAccess::Owned;
}
enum class InitialOwner {Unknown,Active,Absent};
constexpr InitialOwner initialOwner(bool present,DWORD error) {
    return error?InitialOwner::Unknown:present?InitialOwner::Active:InitialOwner::Absent;
}
static_assert(clipAccess(true,true)==ClipAccess::InitialWrite &&
              clipAccess(true,false)==ClipAccess::Reject &&
              clipAccess(false,true)==ClipAccess::Owned && clipAccess(false,false)==ClipAccess::Owned);
static_assert(initialOwner(false,0)==InitialOwner::Absent && initialOwner(true,0)==InitialOwner::Active &&
              initialOwner(false,ERROR_ACCESS_DENIED)==InitialOwner::Unknown &&
              initialOwner(true,ERROR_ACCESS_DENIED)==InitialOwner::Unknown);

// All operations on a possibly shared noninteractive station must prove this
// fixture's lease after acquiring the clipboard, never by a precheck alone.
struct ClipboardFixture {
    HWND owner;
    ClipboardLease receipt{};
    const std::wstring stationName,originalName,desktopName;
    DWORD creatorPid;
    bool firstWrite=true;
    void checkScope() const {
        const auto station=GetProcessWindowStation();
        const auto tid=GetCurrentThreadId();
        DWORD windowPid{};
        if(!creatorPid || GetCurrentProcessId()!=creatorPid ||
           GetWindowThreadProcessId(owner,&windowPid)!=tid || windowPid!=creatorPid ||
           !noninteractiveStation(station) || objectName(station)!=stationName ||
           _wcsicmp(stationName.c_str(),originalName.c_str())==0 ||
           !desktopName.starts_with(desktopPrefix(creatorPid)) ||
           objectName(GetThreadDesktop(tid))!=desktopName) reject("scope","wrong_identity");
    }
    // The clipboard lock prevents a new owner taking over during bootstrap.
    // Counts and the sequence classify metadata only. No old format is opened.
    void open(bool writing,const char* stage) const {
        checkScope();
        if(!OpenClipboard(owner)) reject(stage,"open",GetLastError());
        fixtureLocked=true;
        checkScope(); // re-prove identity under the same lock used for owner and mutation
        const auto access=clipAccess(firstWrite,writing);
        if(access==ClipAccess::InitialWrite) {
            SetLastError(ERROR_SUCCESS);
            const auto previous=GetClipboardOwner();
            const auto ownerError=GetLastError();
            const auto state=initialOwner(previous!=nullptr,ownerError);
            if(state!=InitialOwner::Absent) reject(stage,state==InitialOwner::Active?"initial_active_owner":"owner_query",ownerError);
            SetLastError(ERROR_SUCCESS);
            const int formats=CountClipboardFormats();
            const auto countError=GetLastError();
            if(!formats && countError) reject(stage,"count_formats",countError);
            const bool initialZero=GetClipboardSequenceNumber()==0;
            std::cerr<<"pin_fixture stage=bootstrap reason="
                     <<(formats?(initialZero?"ownerless_formats_seq_zero":"ownerless_formats_seq_present"):
                                (initialZero?"ownerless_empty_seq_zero":"ownerless_empty_seq_present"))
                     <<" WinError=0\n";
        } else if(access!=ClipAccess::Owned || receipt.owner!=owner || receipt.process!=creatorPid ||
                  !receipt.matchesLocked()) reject(stage,"lease_mismatch");
    }
    void closeAt(DWORD sequence,const char* stage) const {
        fixtureLocked=false;
        if(!CloseClipboard()) reject(stage,"close",GetLastError());
        if(!sequence || GetClipboardSequenceNumber()!=sequence) reject(stage,"sequence_drift");
    }
    template<class F> void write(F data) {
        open(true,"write");
        firstWrite=false; // bootstrap is one-shot even if publication fails
        if(!EmptyClipboard()) reject("write","empty",GetLastError());
        data();
        receipt={owner,creatorPid,GetClipboardSequenceNumber()};
        if(!receipt.matchesLocked()) reject("write","new_lease_mismatch");
        closeAt(receipt.sequence,"write");
    }
    void verify() const {
        open(false,"verify");
        closeAt(receipt.sequence,"verify");
    }
    void cleanup() const {
        open(false,"cleanup");
        if(!EmptyClipboard()) reject("cleanup","empty",GetLastError());
        SetLastError(ERROR_SUCCESS);
        const int count=CountClipboardFormats();
        const auto error=GetLastError();
        if(count || error) reject("cleanup","formats_remain",error);
        closeAt(GetClipboardSequenceNumber(),"cleanup");
    }
};

inline std::vector<BYTE> narrowText(const wchar_t* value,UINT page) {
    const int count=WideCharToMultiByte(page,0,value,-1,nullptr,0,nullptr,nullptr);
    if(count<=0) reject("write","text_length",GetLastError());
    std::vector<BYTE> bytes(static_cast<size_t>(count));
    PIN_CHECK("write","text_encoding",WideCharToMultiByte(page,0,value,-1,reinterpret_cast<char*>(bytes.data()),count,nullptr,nullptr)==count);
    return bytes;
}
inline void writeText(ClipboardFixture& fixture,const wchar_t* value) {
    const auto* bytes=reinterpret_cast<const BYTE*>(value);
    const DWORD locale=GetSystemDefaultLCID();
    const auto* loc=reinterpret_cast<const BYTE*>(&locale);
    const auto ansi=narrowText(value,CP_ACP), oem=narrowText(value,CP_OEMCP);
    fixture.write([&] {
        publish(CF_UNICODETEXT,std::vector<BYTE>(bytes,bytes+(wcslen(value)+1)*sizeof(wchar_t)));
        publish(CF_LOCALE,std::vector<BYTE>(loc,loc+sizeof(locale)));
        publish(CF_TEXT,ansi);
        publish(CF_OEMTEXT,oem);
    });
}

inline void checkCrossProcessImages(ClipboardFixture& fixture) {
    const auto self=GetCurrentProcessId();
    PIN_CHECK("scope","private_station",privateStation(self));
    for(UINT format:{CF_DIBV5,CF_DIB,CF_BITMAP}) {
        const auto dib=block(-1,24,BI_RGB,40,{0x33,0x22,0x11,0});
        const auto v5=block(-1,32,BI_BITFIELDS,124,{0x66,0x55,0x44,0x31},
            {0xff0000,0xff00,0xff,0xff000000});
        const std::vector<BYTE> invalid(40,0);
        BITMAPINFO info{};
        memcpy(&info.bmiHeader,dib.data(),sizeof(info.bmiHeader));
        const BYTE bgr[]{0xbb,0x99,0x77,0};
        auto dc=GetDC(nullptr);
        if(!dc) reject("write","acquire_dc",GetLastError());
        auto bmp=CreateDIBitmap(dc,&info.bmiHeader,CBM_INIT,bgr,&info,DIB_RGB_COLORS);
        const auto createError=bmp?0:GetLastError();
        PIN_CHECK("write","release_dc",ReleaseDC(nullptr,dc)==1);
        if(!bmp) reject("write","create_bitmap",createError);
        // Explicit companions prevent format synthesis from hiding a fallback error.
        fixture.write([&] {
            publish(CF_DIB,format==CF_DIB?dib:invalid);
            publish(CF_DIBV5,format==CF_DIBV5?v5:invalid);
            PIN_CHECK("write","publish_bitmap",SetClipboardData(CF_BITMAP,bmp));
        });
        wchar_t exe[32768]{};
        PIN_CHECK("reader","executable",GetModuleFileNameW(nullptr,exe,32768));
        auto cmd=L"\""+std::wstring(exe)+L"\" --read-pin-image "+
            std::to_wstring(self)+L" "+std::to_wstring(format)+L" "+
            std::to_wstring(reinterpret_cast<UINT_PTR>(fixture.receipt.owner))+L" "+
            std::to_wstring(fixture.receipt.sequence);
        auto scope=currentScope();
        STARTUPINFOW si{}; si.cb=sizeof(si); si.lpDesktop=scope.data();
        PROCESS_INFORMATION pi{};
        PIN_CHECK("reader","launch",CreateProcessW(exe,cmd.data(),nullptr,nullptr,FALSE,CREATE_NO_WINDOW,nullptr,nullptr,&si,&pi));
        CloseHandle(pi.hThread);
        const auto wait=WaitForSingleObject(pi.hProcess,5000);
        const auto waitError=wait==WAIT_FAILED?GetLastError():0;
        if(wait!=WAIT_OBJECT_0) {
            TerminateProcess(pi.hProcess,2);
            WaitForSingleObject(pi.hProcess,5000);
        }
        DWORD code{};
        PIN_CHECK("reader","exit_query",GetExitCodeProcess(pi.hProcess,&code));
        CloseHandle(pi.hProcess);
        if(wait!=WAIT_OBJECT_0) reject("reader","wait",waitError);
        if(code!=0) reject("reader","child_failed");
        fixture.verify();
    }
}
} // namespace pin_image_test
