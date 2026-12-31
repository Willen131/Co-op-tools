// Purpose: Guard file handles before scanning with the Rust content ABI
// Entry: scan, checkedFile
// Layer: L4 search
// Thread: Worker-Pool
// Ownership: scoped handles and copied request data
// License: GPL-3.0
#include "search.h"
#include "content_terms.h"
#include "pdf_text.h"
#include <algorithm>
#include <array>
#include <chrono>
#include <shlwapi.h>
#include <msopc.h>
#include <xmllite.h>
#include <filter.h>
#include <filterr.h>
namespace coop::search_omni {
using foundation::ComPtr;
constexpr DWORD skipAttrs=FILE_ATTRIBUTE_OFFLINE|FILE_ATTRIBUTE_REPARSE_POINT|FILE_ATTRIBUTE_RECALL_ON_OPEN|
                         FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS|FILE_ATTRIBUTE_DEVICE;
bool accessible(const Str& path,bool browser) {
    if(!fixtureAllows(path) || (!browser && !safe(path))) return false;
    size_t start=path.starts_with(LR"(\\?\UNC\)")?path.find(L'\\',8):6;
    if(start==Str::npos) return false;
    for(auto end=path.find(L'\\',start+1);end!=Str::npos;end=path.find(L'\\',end+1)) {
        if(GetFileAttributesW(path.substr(0,end).c_str()) & skipAttrs) return false;
    }
    return !(GetFileAttributesW(path.c_str())&skipAttrs);
}
bool readableResult(const Str& path,bool directory) {
    // An attribute lookup alone can succeed for a denied file or directory.
    const auto cut=path.rfind(L'\\');
    if(cut==Str::npos || cut<6) return false;
    constexpr auto share=FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE;
    constexpr auto flags=FILE_FLAG_BACKUP_SEMANTICS|FILE_FLAG_OPEN_REPARSE_POINT|FILE_FLAG_OPEN_NO_RECALL;
    UniqueHandle parent(CreateFileW(path.substr(0,cut==6?7:cut).c_str(),FILE_LIST_DIRECTORY,
        share,nullptr,OPEN_EXISTING,flags,nullptr));
    if(!parent) return false;
    UniqueHandle file(CreateFileW(path.c_str(),directory?FILE_LIST_DIRECTORY:GENERIC_READ,
        share,nullptr,OPEN_EXISTING,flags,nullptr));
    BY_HANDLE_FILE_INFORMATION info{};
    if(!file || GetFileType(file.get())!=FILE_TYPE_DISK || !GetFileInformationByHandle(file.get(),&info) ||
       (info.dwFileAttributes&skipAttrs) || directory!=bool(info.dwFileAttributes&FILE_ATTRIBUTE_DIRECTORY))
        return false;
    Str final(path.size()+1,0);
    auto n=GetFinalPathNameByHandleW(file.get(),final.data(),static_cast<DWORD>(final.size()),FILE_NAME_NORMALIZED);
    return n==path.size() && !_wcsicmp(final.c_str(),path.c_str());
}
UniqueHandle checkedFile(const Str& path,bool browser) {
    if(!accessible(path,browser)) return UniqueHandle{};
    UniqueHandle f(CreateFileW(path.c_str(),GENERIC_READ,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,
        nullptr,OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT|FILE_FLAG_OPEN_NO_RECALL|FILE_FLAG_SEQUENTIAL_SCAN,nullptr));
    BY_HANDLE_FILE_INFORMATION info{};
    if(!f || GetFileType(f.get())!=FILE_TYPE_DISK || !GetFileInformationByHandle(f.get(),&info) ||
       info.nNumberOfLinks!=1 || (info.dwFileAttributes&(skipAttrs|FILE_ATTRIBUTE_DIRECTORY))) return UniqueHandle{};
    Str finalPath(32768,0);
    DWORD n=GetFinalPathNameByHandleW(f.get(),finalPath.data(),32768,FILE_NAME_NORMALIZED);
    if(!n || n>=32768) return UniqueHandle{};
    finalPath.resize(n);
    if(_wcsicmp(finalPath.c_str(),path.c_str()) || (!browser && !safe(finalPath))) return UniqueHandle{};
    return f;
}
namespace {
uint8_t cancelled(const void* p) noexcept {return static_cast<const Token*>(p)->cancelled()?1:0;}
size_t decode(const void*,const uint8_t* bytes,size_t count,uint32_t,uint16_t* dest,size_t cap) noexcept {
    if(count>INT_MAX || cap>INT_MAX) return 0;
    return static_cast<size_t>(MultiByteToWideChar(936,0,reinterpret_cast<const char*>(bytes),static_cast<int>(count),
            reinterpret_cast<wchar_t*>(dest),static_cast<int>(cap)));
}
void emit(void* context,uint32_t line,const uint16_t* data,size_t n,uint32_t offset,uint32_t length) noexcept {
    try {
        auto& hit=*static_cast<Hit*>(context);
        if(offset>n || length>n-offset) return;
        // Rust already crops on UTF-16 boundaries and includes any leading ellipsis.
        hit.snippet.assign(reinterpret_cast<const wchar_t*>(data),n);
        hit.matchOffset=offset;
        hit.matchLen=length;
        hit.line=line;
    } catch(...) {}
}
struct ViewGuard {const uint8_t* ptr; ~ViewGuard(){ if(ptr) UnmapViewOfFile(ptr); } };
bool text(const uint8_t* data,size_t size,const ContentTerms& query,Token* token,Hit* hit) {
    __try {
        size_t bom{};
        uint32_t encoding=coop_rs_detect_encoding(data,size,&bom);
        return encoding && bom<size && coop_rs_scan_mapped_text(data+bom,size-bom,encoding,query.terms.data(),query.bytes.data(),
            query.terms.size(),query.sensitive,1,cancelled,token,decode,nullptr,emit,hit);
    } __except(GetExceptionCode()==EXCEPTION_IN_PAGE_ERROR?EXCEPTION_EXECUTE_HANDLER:EXCEPTION_CONTINUE_SEARCH) {return false;}
}
constexpr size_t maxChars=4*1024*1024;
constexpr size_t maxOpcPartBytes=16*1024*1024;
constexpr size_t maxOpcTotalBytes=32*1024*1024;
constexpr size_t maxOpcXmlNodes=500000;
bool validateOpcZip(std::span<const BYTE> data) noexcept {
    if(data.size()<22 || memcmp(data.data(),"PK\x03\x04",4)!=0) return false;
    auto rd16=[](const BYTE* p) noexcept -> uint16_t { return uint16_t(p[0])|(uint16_t(p[1])<<8); };
    auto rd32=[](const BYTE* p) noexcept -> uint32_t {
        return uint32_t(p[0])|(uint32_t(p[1])<<8)|(uint32_t(p[2])<<16)|(uint32_t(p[3])<<24);
    };
    const size_t minPos=data.size()>65557u?data.size()-65557u:0u;
    size_t eocd=data.size();
    for(size_t i=data.size()-22u;;--i) {
        if(data[i]=='P' && data[i+1]=='K' && data[i+2]==5 && data[i+3]==6 &&
           i+22u+rd16(data.data()+i+20)==data.size()) { eocd=i; break; }
        if(i==minPos) break;
    }
    if(eocd==data.size()) return false;
    const uint16_t entries=rd16(data.data()+eocd+10);
    const uint32_t cdSize=rd32(data.data()+eocd+12);
    const uint32_t cdOff=rd32(data.data()+eocd+16);
    if(rd16(data.data()+eocd+4)!=0 || rd16(data.data()+eocd+6)!=0 || !entries || entries>4096u ||
       uint64_t{cdOff}+cdSize>eocd) return false;
    size_t pos=cdOff;
    const size_t cdEnd=size_t{cdOff}+cdSize;
    uint64_t totalUncomp=0;
    for(uint16_t idx=0;idx<entries;++idx) {
        if(pos+46u>cdEnd || memcmp(data.data()+pos,"PK\x01\x02",4)!=0) return false;
        const uint32_t uncomp=rd32(data.data()+pos+24);
        const uint32_t locOff=rd32(data.data()+pos+42);
        if(uncomp==0xFFFFFFFFu || uncomp>32u*1024u*1024u || locOff>=eocd) return false;
        totalUncomp+=uncomp;
        if(totalUncomp>64u*1024u*1024u) return false;
        const size_t step=46u+size_t{rd16(data.data()+pos+28)}+size_t{rd16(data.data()+pos+30)}+size_t{rd16(data.data()+pos+32)};
        if(step>cdEnd-pos) return false;
        pos+=step;
    }
    return true;
}
class BoundedOpcStream final : public IStream {
    std::atomic_ulong refs_{1};
    ComPtr<IStream> inner_;
    size_t partLeft_;
    size_t& totalLeft_;
    Token token_;
public:
    BoundedOpcStream(ComPtr<IStream> in,size_t partCap,size_t& totalLeft,Token tok) noexcept
        : inner_(std::move(in)),partLeft_(partCap),totalLeft_(totalLeft),token_(tok) {}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid,void** out) noexcept override {
        if(!out) return E_POINTER;
        *out=nullptr;
        if(riid==__uuidof(IUnknown) || riid==__uuidof(ISequentialStream) || riid==__uuidof(IStream)) {
            *out=static_cast<IStream*>(this); AddRef(); return S_OK;
        }
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() noexcept override { return ++refs_; }
    ULONG STDMETHODCALLTYPE Release() noexcept override { const ULONG n=--refs_; if(!n) delete this; return n; }
    HRESULT STDMETHODCALLTYPE Read(void* buf,ULONG cb,ULONG* pcbRead) noexcept override {
        if(pcbRead) *pcbRead=0;
        if(token_.cancelled()) return E_ABORT;
        if(!cb) return S_OK;
        const size_t avail=std::min(partLeft_,totalLeft_);
        if(!avail) {
            BYTE extra{};
            ULONG probe=0;
            const HRESULT hr=inner_->Read(&extra,1,&probe);
            if(FAILED(hr)) return hr;
            return probe?STG_E_MEDIUMFULL:S_FALSE;
        }
        const ULONG want=static_cast<ULONG>(std::min<size_t>(cb,avail+1u));
        ULONG got=0;
        const HRESULT hr=inner_->Read(buf,want,&got);
        if(FAILED(hr)) return hr;
        if(got>avail) return STG_E_MEDIUMFULL;
        partLeft_-=got; totalLeft_-=got;
        if(pcbRead) *pcbRead=got;
        return hr;
    }
    HRESULT STDMETHODCALLTYPE Write(const void*,ULONG,ULONG*) noexcept override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE Seek(LARGE_INTEGER,DWORD,ULARGE_INTEGER*) noexcept override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetSize(ULARGE_INTEGER) noexcept override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CopyTo(IStream*,ULARGE_INTEGER,ULARGE_INTEGER*,ULARGE_INTEGER*) noexcept override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE Commit(DWORD) noexcept override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE Revert() noexcept override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE LockRegion(ULARGE_INTEGER,ULARGE_INTEGER,DWORD) noexcept override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE UnlockRegion(ULARGE_INTEGER,ULARGE_INTEGER,DWORD) noexcept override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE Stat(STATSTG* st,DWORD f) noexcept override { return inner_->Stat(st,f); }
    HRESULT STDMETHODCALLTYPE Clone(IStream**) noexcept override { return E_NOTIMPL; }
};
bool office(IStream* input,Str& out,Token token) {
    ComPtr<IOpcFactory> factory;
    ComPtr<IOpcPackage> package;
    ComPtr<IOpcPartSet> parts;
    ComPtr<IOpcPartEnumerator> enumerator;
    if(FAILED(CoCreateInstance(__uuidof(OpcFactory),nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(&factory))) ||
       FAILED(factory->ReadPackageFromStream(input,OPC_READ_DEFAULT,&package)) ||
       FAILED(package->GetPartSet(&parts)) || FAILED(parts->GetEnumerator(&enumerator))) return false;
    BOOL more{};
    size_t declaredBytes=0,actualRemaining=maxOpcTotalBytes,xmlNodes=0;
    for(int i=0;i<2048 && !token.cancelled();++i) {
        if(FAILED(enumerator->MoveNext(&more))) return false;
        if(!more) return !out.empty();
        ComPtr<IOpcPart> part;
        ComPtr<IOpcPartUri> uri;
        if(FAILED(enumerator->GetCurrent(&part)) || FAILED(part->GetName(&uri))) return false;
        BSTR raw{};
        if(FAILED(uri->GetPath(&raw))) continue;
        Str name=lower(raw?raw:L"");
        SysFreeString(raw);
        if(!name.ends_with(L".xml") || !(name==L"/word/document.xml" || name.starts_with(L"/word/header") ||
            name.starts_with(L"/word/footer") || name.starts_with(L"/ppt/slides/slide") ||
            name==L"/xl/sharedstrings.xml" || name.starts_with(L"/xl/worksheets/sheet"))) continue;
        ComPtr<IStream> stream;
        STATSTG stat{};
        if(FAILED(part->GetContentStream(&stream)) || !stream || FAILED(stream->Stat(&stat,STATFLAG_NONAME)) ||
           stat.cbSize.QuadPart>maxOpcPartBytes || (declaredBytes+=static_cast<size_t>(stat.cbSize.QuadPart))>maxOpcTotalBytes)
            return false;
        ComPtr<IStream> bounded;
        bounded.Attach(new BoundedOpcStream(std::move(stream),maxOpcPartBytes,actualRemaining,token));
        ComPtr<IXmlReader> xml;
        if(FAILED(CreateXmlReader(__uuidof(IXmlReader),reinterpret_cast<void**>(xml.GetAddressOf()),nullptr)) ||
           FAILED(xml->SetProperty(XmlReaderProperty_DtdProcessing,DtdProcessing_Prohibit)) ||
           FAILED(xml->SetProperty(XmlReaderProperty_MaxElementDepth,256)) ||
           FAILED(xml->SetInput(bounded.Get()))) return false;
        XmlNodeType type{};
        HRESULT hr{};
        while((hr=xml->Read(&type))==S_OK) {
            if(token.cancelled() || ++xmlNodes>maxOpcXmlNodes) return false;
            if(type!=XmlNodeType_Text && type!=XmlNodeType_CDATA) continue;
            const wchar_t* chars{};
            UINT len{};
            if(FAILED(xml->GetValue(&chars,&len)) || out.size()+len+1>maxChars) return false;
            out.append(chars,len); out+=L'\n';
        }
        if(FAILED(hr)) return false;
    }
    return false;
}
using BindDocument=HRESULT(STDAPICALLTYPE*)(IStream*,IUnknown*,void**);
using Clock=std::chrono::steady_clock;
struct FilterKey {
    Str path;
    uint64_t stamp{};
    bool operator==(const FilterKey&) const=default;
};
struct FilterJob {
    FilterKey key;
    std::shared_ptr<const std::vector<BYTE>> input;
    UniqueHandle identity;
    Clock::time_point deadline;
    std::atomic_bool abandoned{};
    std::condition_variable_any ready;
    Str document;
    bool done{},success{};
    bool stopped() const noexcept {return abandoned.load() || Clock::now()>=deadline;}
};
struct FilterGate {
    std::mutex mutex;
    std::array<FilterJob*,2> active{};
    std::array<FilterKey,128> failures{};
    size_t next{};

    // Caller holds mutex. Active jobs also suppress repeats while a timed-out call is stuck.
    bool blocked(const FilterKey& key) const {
        return std::find(failures.begin(),failures.end(),key)!=failures.end() ||
            std::any_of(active.begin(),active.end(),[&](auto job){return job && job->key==key;});
    }
};
const std::shared_ptr<FilterGate>& filterGate() {
    static const auto gate=std::make_shared<FilterGate>();
    return gate;
}
template<typename T> T queryProc(const char* name) {
    static const auto dll=LoadLibraryExW(L"query.dll",nullptr,LOAD_LIBRARY_SEARCH_SYSTEM32);
    const auto address=dll?GetProcAddress(dll,name):nullptr;
    T fn{};
    static_assert(sizeof(fn)==sizeof(address));
    memcpy(&fn,&address,sizeof(fn));
    return fn;
}
HRESULT STDAPICALLTYPE systemFilter(IStream* input,IUnknown* outer,void** result) {
    const auto load=queryProc<BindDocument>("BindIFilterFromStream");
    return load?load(input,outer,result):E_NOTIMPL;
}
// Anonymous streams may have no registered class. Ask the OS for a filter by
// format only, then supply exactly the same memory stream through IPersistStream.
IFilter* bindByFormat(IStream* stream,std::span<const BYTE> input) {
    if(input.size()<5) return nullptr;
    const auto format=memcmp(input.data(),"{\\rtf",5)==0?L".rtf":
                      memcmp(input.data(),"%PDF-",5)==0?L".pdf":nullptr;
    using Load=HRESULT(STDAPICALLTYPE*)(LPCWSTR,IUnknown*,void**);
    const auto load=queryProc<Load>("LoadIFilter");
    IFilter* filter{};
    IPersistStream* persist{};
    if(!format || !load || FAILED(stream->Seek({},STREAM_SEEK_SET,nullptr)) ||
       FAILED(load(format,nullptr,reinterpret_cast<void**>(&filter))) || !filter ||
       FAILED(filter->QueryInterface(IID_PPV_ARGS(&persist))) || !persist || FAILED(persist->Load(stream))) return nullptr;
    return filter;
}
struct Apartment {
    HRESULT hr=CoInitializeEx(nullptr,COINIT_MULTITHREADED);
    ~Apartment(){if(SUCCEEDED(hr)) CoUninitialize();}
};
bool readChunk(IFilter& filter,FilterJob& job) {
    while(!job.stopped()) {
        wchar_t chars[4096]{};
        ULONG n=4096;
        auto hr=filter.GetText(&n,chars);
        if(hr==FILTER_E_NO_MORE_TEXT || hr==FILTER_E_NO_TEXT) return true;
        if(FAILED(hr) || !n || n>4096 || job.document.size()+n>=maxChars) return false;
        job.document.append(chars,n);
        job.document+=L'\n';
        if(hr==FILTER_S_LAST_TEXT) return true;
    }
    return false;
}
bool collectText(IFilter& filter,FilterJob& job) {
    ULONG flags{};
    if(job.stopped() || FAILED(filter.Init(IFILTER_INIT_CANON_PARAGRAPHS|IFILTER_INIT_APPLY_INDEX_ATTRIBUTES,
                                          0,nullptr,&flags))) return false;
    while(!job.stopped()) {
        STAT_CHUNK chunk{};
        auto hr=filter.GetChunk(&chunk);
        if(hr==FILTER_E_END_OF_CHUNKS) return true;
        if(FAILED(hr) || ((chunk.flags&CHUNK_TEXT) && !readChunk(filter,job))) return false;
    }
    return false;
}
bool filterText(FilterJob& job,BindDocument loader) {
    if(job.stopped() || (job.identity && !SetThreadToken(nullptr,job.identity.get()))) return false;
    struct Revert {
        bool active;
        ~Revert(){if(active && !RevertToSelf()) std::terminate();}
    } revert{bool(job.identity)};
    Apartment init;
    if(FAILED(init.hr)) return false;
    ComPtr<IStream> input;
    input.Attach(SHCreateMemStream(job.input->data(),static_cast<UINT>(job.input->size())));
    ComPtr<IFilter> filter;
    return input && SUCCEEDED(loader(input.Get(),nullptr,reinterpret_cast<void**>(filter.GetAddressOf()))) &&
        filter && collectText(*filter.Get(),job);
}
// Only injected in-memory test callbacks run here. A stuck callback retains its
// slot through COM teardown. No borrowed query Token or Hit crosses this boundary.
void runFilter(std::shared_ptr<FilterGate> gate,std::shared_ptr<FilterJob> job,
               size_t slot,BindDocument loader) noexcept {
    bool success=false;
    try { success=filterText(*job,loader); } catch(...) {}
    {
        std::lock_guard lock(gate->mutex);
        gate->active[slot]=nullptr;
        const bool expired=Clock::now()>=job->deadline;
        if(expired || (!success && !job->abandoned.load()))
            gate->failures[gate->next++%gate->failures.size()]=std::move(job->key);
        job->success=success && !expired && !job->abandoned.load();
        job->done=true;
    }
    job->ready.notify_all();
}
bool boundedFilter(FilterKey key,std::shared_ptr<const std::vector<BYTE>> bytes,Str& out,
                   Token token,BindDocument loader,DWORD timeoutMs) {
    auto job=std::make_shared<FilterJob>();
    const bool isolated=!loader || loader==systemFilter;
    if(!isolated) {
        HANDLE identity{};
        if(!OpenThreadToken(GetCurrentThread(),TOKEN_IMPERSONATE,TRUE,&identity) && GetLastError()!=ERROR_NO_TOKEN)
            return false;
        job->identity.reset(identity);
    }
    job->key=std::move(key);
    job->input=std::move(bytes);
    auto stop=token.interrupt();
    const auto& gate=filterGate();
    std::unique_lock lock(gate->mutex);
    auto slot=std::find(gate->active.begin(),gate->active.end(),nullptr);
    if(slot==gate->active.end() || gate->blocked(job->key) || token.cancelled()) return false;
    job->deadline=Clock::now()+std::chrono::milliseconds(timeoutMs);
    *slot=job.get();
    if(isolated) {
        lock.unlock();
        const bool ok=ifilter::request(*job->input,out,token,timeoutMs);
        lock.lock();
        *slot=nullptr;
        if(!ok && !token.cancelled()) gate->failures[gate->next++%gate->failures.size()]=std::move(job->key);
        return ok && !token.cancelled();
    }
    try {
        std::thread(runFilter,gate,job,static_cast<size_t>(slot-gate->active.begin()),loader).detach();
    } catch(...) {
        *slot=nullptr;
        return false;
    }
    if(!job->ready.wait_until(lock,stop,job->deadline,[&]{return job->done;})) {
        job->abandoned.store(true);
        return false;
    }
    if(!job->success || token.cancelled()) return false;
    out=std::move(job->document);
    return !out.empty();
}
}
// Child only. Keep COM references alive until the one-shot process exits to
// avoid arbitrary filter Release and apartment teardown after the final frame.
bool ifilter::extractInChild(std::span<const BYTE> input,Str& output) {
    auto stream=SHCreateMemStream(input.data(),static_cast<UINT>(input.size()));
    if(!stream) return false;
    IFilter* filter{};
    if(FAILED(systemFilter(stream,nullptr,reinterpret_cast<void**>(&filter))) || !filter)
        filter=bindByFormat(stream,input);
    FilterJob job;
    job.deadline=Clock::time_point::max();
    if(!filter || !collectText(*filter,job)) return false;
    output=std::move(job.document);
    return true;
}
bool scanWithFilter(Hit& h,const ContentTerms& query,Token token,BindDocument loader,DWORD timeoutMs) {
    const auto& terms=query.terms;
    if(terms.empty() || token.cancelled()) return false;
    auto dot=h.path.rfind(L'.');
    if(dot==Str::npos || h.path.size()-dot>5) return false;
    auto ext=lower(View(h.path).substr(dot));
    bool opc=ext==L".docx" || ext==L".xlsx" || ext==L".pptx";
    bool filter=ext==L".pdf" || ext==L".doc" || ext==L".xls" || ext==L".ppt" || ext==L".rtf";
    static const std::unordered_set<Str> plain={L".txt",L".md",L".log",L".ini",L".xml",L".json",L".js",L".py",L".rs",
        L".csv",L".tsv",L".htm",L".html",L".css",L".ts",L".tsx",L".jsx",L".cpp",L".c",L".h",L".hpp",L".java",L".go",
        L".lua",L".srt",L".yaml",L".yml",L".toml",L".dxf",L".sql",L".ps1",L".sh",L".bat",L".cs",L".tex",L".svg"};
    if(!opc && !filter && !plain.contains(ext)) return false;
    auto file=checkedFile(h.path);
    LARGE_INTEGER len{};
    if(!file || !GetFileSizeEx(file.get(),&len) || len.QuadPart<=0 ||
       len.QuadPart>(opc||filter?32:128)*1024*1024) return false;
    if(opc || filter) {
        FilterKey key;
        if(filter) {
            FILETIME stamp{};
            if(!timeoutMs || !GetFileTime(file.get(),nullptr,nullptr,&stamp)) return false;
            key={h.path,(uint64_t(stamp.dwHighDateTime)<<32)|stamp.dwLowDateTime};
            const auto& gate=filterGate();
            std::lock_guard lock(gate->mutex);
            if(ext!=L".pdf" && (gate->blocked(key) ||
               std::find(gate->active.begin(),gate->active.end(),nullptr)==gate->active.end())) return false;
        }
        auto bytes=std::make_shared<std::vector<BYTE>>(len.LowPart);
        DWORD n{};
        if(!ReadFile(file.get(),bytes->data(),len.LowPart,&n,nullptr) || n!=len.LowPart || token.cancelled()) return false;
        if(opc && !validateOpcZip(*bytes)) return false;
        if(ext==L".pdf" && (n<5 || memcmp(bytes->data(),"%PDF-",5))) return false;
        Str document;
        auto matched=[&] {
            return coop_rs_match_utf16_document(reinterpret_cast<const uint16_t*>(document.data()),
                document.size(),terms.data(),terms.size(),query.sensitive,1,cancelled,&token,emit,&h)!=0;
        };
        if(opc) {
            Apartment init;
            if(FAILED(init.hr)) return false;
            ComPtr<IStream> stream;
            stream.Attach(SHCreateMemStream(bytes->data(),n));
            return stream && office(stream.Get(),document,token) && matched();
        }
        if(boundedFilter(std::move(key),bytes,document,token,loader,timeoutMs) && matched()) return true;
        document.clear();
        return ext==L".pdf" && !token.cancelled() && pdf::extract(*bytes,document,token) && matched();
    }
    UniqueHandle mapping(CreateFileMappingW(file.get(),nullptr,PAGE_READONLY,0,len.LowPart,nullptr));
    if(!mapping) return false;
    ViewGuard view{static_cast<const uint8_t*>(MapViewOfFile(mapping.get(),FILE_MAP_READ,0,0,len.LowPart))};
    return view.ptr && text(view.ptr,len.LowPart,query,&token,&h);
}
bool scan(Hit& h,const std::vector<Str>& words,bool sensitive,Token token) {
    return scan(h,ContentTerms(words,sensitive),token);
}
bool scan(Hit& h,const ContentTerms& query,Token token) {
    return scanWithFilter(h,query,token,systemFilter,2000);
}
}
