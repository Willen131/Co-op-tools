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
bool office(IStream* input,Str& out,Token token) {
    ComPtr<IOpcFactory> factory;
    ComPtr<IOpcPackage> package;
    ComPtr<IOpcPartSet> parts;
    ComPtr<IOpcPartEnumerator> enumerator;
    if(FAILED(CoCreateInstance(__uuidof(OpcFactory),nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(&factory))) ||
       FAILED(factory->ReadPackageFromStream(input,OPC_READ_DEFAULT,&package)) ||
       FAILED(package->GetPartSet(&parts)) || FAILED(parts->GetEnumerator(&enumerator))) return false;
    BOOL more{};
    size_t bytes=0;
    for(int i=0;i<2048 && !token.cancelled();++i) {
        if(FAILED(enumerator->MoveNext(&more))) return false;
        if(!more) return !out.empty();
        ComPtr<IOpcPart> part;
        ComPtr<IOpcPartUri> uri;
        if(FAILED(enumerator->GetCurrent(&part)) || FAILED(part->GetName(&uri))) return false;
        BSTR raw{};
        if(FAILED(uri->GetPath(&raw))) continue;
        Str name(raw?raw:L"");
        SysFreeString(raw);
        if(!name.ends_with(L".xml") || !(name==L"/word/document.xml" || name.starts_with(L"/word/header") ||
            name.starts_with(L"/word/footer") || name.starts_with(L"/ppt/slides/slide") ||
            name==L"/xl/sharedStrings.xml" || name.starts_with(L"/xl/worksheets/sheet"))) continue;
        ComPtr<IStream> stream;
        STATSTG stat{};
        if(FAILED(part->GetContentStream(&stream)) || FAILED(stream->Stat(&stat,STATFLAG_NONAME)) ||
           stat.cbSize.QuadPart>16*1024*1024 || (bytes+=stat.cbSize.QuadPart)>32*1024*1024) return false;
        ComPtr<IXmlReader> xml;
        if(FAILED(CreateXmlReader(__uuidof(IXmlReader),reinterpret_cast<void**>(xml.GetAddressOf()),nullptr)) ||
           FAILED(xml->SetProperty(XmlReaderProperty_DtdProcessing,DtdProcessing_Prohibit)) ||
           FAILED(xml->SetInput(stream.Get()))) return false;
        XmlNodeType type{};
        HRESULT hr{};
        while((hr=xml->Read(&type))==S_OK) {
            if(token.cancelled()) return false;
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
bool filterText(IStream* input,Str& out,Token token) {
    using Bind=HRESULT(STDAPICALLTYPE*)(IStream*,IUnknown*,void**);
    // Retain the system module reference for the lifetime of the cached entry point.
    static const Bind loadDocumentFilter=[]() noexcept -> Bind {
        const auto dll=LoadLibraryExW(L"query.dll",nullptr,LOAD_LIBRARY_SEARCH_SYSTEM32);
        if(!dll) return nullptr;
        const auto address=GetProcAddress(dll,"BindIFilterFromStream");
        Bind fn{};
        static_assert(sizeof(fn)==sizeof(address));
        memcpy(&fn,&address,sizeof(fn));
        if(!fn) FreeLibrary(dll);
        return fn;
    }();
    ComPtr<IFilter> filter;
    ULONG flags{};
    if(!loadDocumentFilter || FAILED(loadDocumentFilter(input,nullptr,reinterpret_cast<void**>(filter.GetAddressOf()))) || !filter ||
       FAILED(filter->Init(IFILTER_INIT_CANON_PARAGRAPHS|IFILTER_INIT_APPLY_INDEX_ATTRIBUTES,0,nullptr,&flags))) return false;
    auto start=GetTickCount64();
    STAT_CHUNK chunk{};
    while(!token.cancelled() && GetTickCount64()-start<2000 && SUCCEEDED(filter->GetChunk(&chunk))) {
        if(!(chunk.flags&CHUNK_TEXT)) continue;
        while(!token.cancelled() && GetTickCount64()-start<2000) {
            wchar_t chars[4096]{};
            ULONG n=4096;
            auto hr=filter->GetText(&n,chars);
            if(FAILED(hr) || !n || n>4096) break;
            if(out.size()+n>=maxChars) return false;
            out.append(chars,n);out+=L'\n';
            if(hr==FILTER_S_LAST_TEXT) break;
        }
    }
    return !out.empty();
}
}
bool scan(Hit& h,const std::vector<Str>& words,bool sensitive,Token token) {
    return scan(h,ContentTerms(words,sensitive),token);
}
bool scan(Hit& h,const ContentTerms& query,Token token) {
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
        struct Init {HRESULT hr=CoInitializeEx(nullptr,COINIT_MULTITHREADED);
            ~Init(){ if(SUCCEEDED(hr)) CoUninitialize(); }} init;
        if(FAILED(init.hr) && ext!=L".pdf") return false;
        std::vector<BYTE> bytes(len.LowPart);
        DWORD n{};
        if(!ReadFile(file.get(),bytes.data(),len.LowPart,&n,nullptr) || n!=len.LowPart || token.cancelled()) return false;
        if(opc && (n<4 || memcmp(bytes.data(),"PK\x03\x04",4))) return false;
        if(ext==L".pdf" && (n<5 || memcmp(bytes.data(),"%PDF-",5))) return false;
        ComPtr<IStream> stream;
        if(SUCCEEDED(init.hr)) stream.Attach(SHCreateMemStream(bytes.data(),n));
        Str document;
        auto matched=[&] {
            return coop_rs_match_utf16_document(reinterpret_cast<const uint16_t*>(document.data()),
                document.size(),terms.data(),terms.size(),query.sensitive,1,cancelled,&token,emit,&h)!=0;
        };
        if(stream && (opc?office(stream.Get(),document,token):filterText(stream.Get(),document,token)) &&
           matched()) return true;
        document.clear();
        return ext==L".pdf" && !token.cancelled() && pdf::extract(bytes,document,token) && matched();
    }
    UniqueHandle mapping(CreateFileMappingW(file.get(),nullptr,PAGE_READONLY,0,len.LowPart,nullptr));
    if(!mapping) return false;
    ViewGuard view{static_cast<const uint8_t*>(MapViewOfFile(mapping.get(),FILE_MAP_READ,0,0,len.LowPart))};
    return view.ptr && text(view.ptr,len.LowPart,query,&token,&h);
}
}
