// Purpose: count per-process ALPC ports, kernel handles and GUI resources.
// Entry: handle_sample(host_pid,shell_pid).
// Scope: read-only x64 Windows extended system handle snapshot.
// Thread: foreground controller only.
// Ownership: buffers and query handles are local to each measurement.
// Failure: unavailable, truncated or inconsistent snapshots throw.
#pragma once
#include "physical.h"
#include <winternl.h>
#include <array>
#include <memory>
#include <map>
#include <stdexcept>

namespace physical {
using Sample=std::array<DWORD,8>;
namespace audit {
struct TypeInfo {
    UNICODE_STRING name;
    ULONG counts[12], invalid;
    GENERIC_MAPPING access;
    ULONG valid;
    BOOLEAN security, maintain;
    UCHAR index, reserved;
    ULONG pool, paged, nonpaged;
};
struct Entry {
    void* object;
    ULONG_PTR pid, handle;
    ULONG access;
    USHORT trace, type;
    ULONG attributes, reserved;
};
static_assert(sizeof(TypeInfo)==104 && offsetof(TypeInfo,index)==90 && sizeof(Entry)==40);

struct TypeTable {
    USHORT port{};
    std::map<USHORT,std::string> names;
};
inline TypeTable object_types() {
    TypeTable types;
    std::vector<BYTE> buffer(1024*1024);
    ULONG bytes{};
    if (NtQueryObject(nullptr,static_cast<OBJECT_INFORMATION_CLASS>(3),buffer.data(),
                      ULONG(buffer.size()),&bytes)<0 || bytes<8 || bytes>buffer.size())
        throw std::runtime_error("object type table unavailable");
    auto count=*reinterpret_cast<const ULONG*>(buffer.data());
    size_t offset=8;
    for (ULONG i=0;i<count && offset+sizeof(TypeInfo)<=bytes;++i) {
        auto& type=*reinterpret_cast<const TypeInfo*>(buffer.data()+offset);
        offset+=sizeof(type);
        auto& name=type.name;
        if (offset+name.MaximumLength>bytes || name.Length>name.MaximumLength || name.Length%2 ||
            reinterpret_cast<const BYTE*>(name.Buffer)!=buffer.data()+offset) break;
        if (type.index) {
            const auto label=std::wstring_view(name.Buffer,name.Length/2);
            types.names.emplace(type.index,utf8(label));
            if(label==L"ALPC Port") types.port=type.index;
        }
        offset+=(size_t(name.MaximumLength)+7)&~size_t(7);
    }
    if (!types.port) throw std::runtime_error("ALPC Port type unresolved");
    return types;
}
inline void read_process(DWORD pid,DWORD* output) {
    std::unique_ptr<void,decltype(&CloseHandle)> process(
        OpenProcess(PROCESS_QUERY_INFORMATION|SYNCHRONIZE,FALSE,pid),CloseHandle);
    if (!process || WaitForSingleObject(process.get(),0)!=WAIT_TIMEOUT ||
        !GetProcessHandleCount(process.get(),output) || !output[0])
        throw std::runtime_error("live process count unavailable");
    for (auto which:{GR_GDIOBJECTS,GR_USEROBJECTS}) {
        SetLastError(ERROR_SUCCESS);
        DWORD value=GetGuiResources(process.get(),which);
        if (!value && GetLastError()!=ERROR_SUCCESS) throw std::runtime_error("GUI resources unavailable");
        output[1+which]=value;
    }
}
}

using HandleTypes=std::array<std::map<std::string,DWORD>,2>;
using Sections=std::array<std::map<std::string,std::string>,2>;
// Keep the raw snapshots. Only documented IME mappings in the session's
// named-object directory can be attributed outside the product.
inline DWORD ime_sections(const std::map<std::string,std::string>& sections) {
    DWORD n{};
    for(const auto& [handle,name]:sections) {
        if(!name.starts_with("\\Sessions\\")) continue;
        const auto end=name.find_first_not_of("0123456789",10);
        if(end==10 || end==std::string::npos) continue;
        auto leaf=std::string_view(name).substr(end);
        if(!leaf.starts_with("\\BaseNamedObjects\\")) continue;
        leaf.remove_prefix(18);
        if(leaf.find('\\')!=leaf.npos) continue;
        if(leaf.starts_with("SGPY_") || leaf.starts_with("SogouIme") || leaf.starts_with("sogouime") ||
           (leaf.starts_with("sgime_") && leaf.find(".filemap.sogouime")!=leaf.npos)) ++n;
    }
    return n;
}
struct Resources {
    Sample counts;
    HandleTypes types;
    Sections sections;
    bool covers(const Resources& end,const std::vector<HandleTypes>& tail) const {
        if(tail.size()!=50) return false;
        for(size_t p=0;p<2;++p) {
            const auto a=ime_sections(sections[p]),b=ime_sections(end.sections[p]);
            if(counts[4*p]<a || end.counts[4*p]<b) return false;
            auto count=[](const auto& map,const char* key) {auto it=map.find(key);return it==map.end()?0u:it->second;};
            DWORD resident{};
            const auto factories=count(types[p],"TpWorkerFactory");
            for(size_t j=1;j<4;++j) if(end.counts[4*p+j]>counts[4*p+j]) return false;
            for(const auto& [kind,n]:end.types[p]) {
                auto it=types[p].find(kind);
                const DWORD prior=it==types[p].end()?0:it->second;
                if(kind=="Section") {
                    if(n!=end.sections[p].size() || prior!=sections[p].size() || n-b>prior-a) return false;
                } else if(n>prior) {
                    if(!factories || (kind!="Thread" && kind!="Event" && kind!="Semaphore" && kind!="Timer")) return false;
                    resident+=n-prior;
                    // Require an established pool and a flat final plateau. Reject
                    // even a one-handle step during the last 50 observations.
                    for(const auto& t:tail) if(count(t[p],"TpWorkerFactory")!=factories ||
                        count(t[p],kind.c_str())!=n) return false;
                }
            }
            if(resident>2 || end.counts[4*p]-b>counts[4*p]-a+resident) return false;
        }
        return true;
    }
};
inline std::string section_name(HANDLE process,ULONG_PTR value) {
    HANDLE local{};
    if(!DuplicateHandle(process,reinterpret_cast<HANDLE>(value),GetCurrentProcess(),&local,
                        0,FALSE,0)) return "<closed or inaccessible>";
    std::unique_ptr<void,decltype(&CloseHandle)> copy(local,CloseHandle);
    // A handle can be recycled after enumeration. Never query a pipe/file name.
    alignas(8) BYTE buffer[8192]{};
    ULONG bytes{};
    auto query=[&](int kind)->std::wstring_view {
        if(NtQueryObject(local,static_cast<OBJECT_INFORMATION_CLASS>(kind),buffer,sizeof(buffer),&bytes)<0 ||
           bytes<sizeof(UNICODE_STRING) || bytes>sizeof(buffer)) return L"<unavailable>";
        auto& s=*reinterpret_cast<const UNICODE_STRING*>(buffer);
        if(!s.Length) return L"<unnamed>";
        auto p=reinterpret_cast<ULONG_PTR>(s.Buffer),base=reinterpret_cast<ULONG_PTR>(buffer);
        if(s.Length%2 || s.Length>bytes || p<base || p-base>bytes-s.Length) return L"<invalid>";
        return {s.Buffer,s.Length/2u};
    };
    return query(2)==L"Section" ? utf8(query(1)) : "<reused>";
}
inline Sample handle_sample(DWORD host_pid,DWORD shell_pid,HandleTypes* counts=nullptr,Sections* sections=nullptr) {
    static const auto types=audit::object_types();
    if(counts) *counts={};
    Sample sample{};
    audit::read_process(host_pid,sample.data());
    audit::read_process(shell_pid,sample.data()+4);
    using Owner=std::unique_ptr<void,decltype(&CloseHandle)>;
    Owner processes[]{Owner(nullptr,CloseHandle),Owner(nullptr,CloseHandle)};
    if(sections) {
        *sections={};
        processes[0].reset(OpenProcess(PROCESS_DUP_HANDLE,FALSE,host_pid));
        processes[1].reset(OpenProcess(PROCESS_DUP_HANDLE,FALSE,shell_pid));
        if(!processes[0] || !processes[1]) throw std::runtime_error("section inspection unavailable");
    }
    ULONG bytes{};
    constexpr ULONG limit=256*1024*1024;
    std::vector<BYTE> table(8*1024*1024);
    for (;;) {
        auto status=NtQuerySystemInformation(static_cast<SYSTEM_INFORMATION_CLASS>(64),
            table.data(),ULONG(table.size()),&bytes);
        if (status>=0) break;
        if (ULONG(status)!=0xc0000004u || bytes>=limit || table.size()>=limit)
            throw std::runtime_error("system handles unavailable");
        table.resize((std::max)(ULONG(table.size())*2,bytes));
    }
    if (bytes<16 || bytes>table.size()) throw std::runtime_error("invalid handle table");
    auto n=*reinterpret_cast<const ULONG_PTR*>(table.data());
    if (n>(bytes-16)/sizeof(audit::Entry)) throw std::runtime_error("truncated handle table");
    auto entries=reinterpret_cast<const audit::Entry*>(table.data()+16);
    DWORD seen[2]{};
    for (size_t i=0;i<n;++i) {
        auto& item=entries[i];
        if (item.pid!=host_pid && item.pid!=shell_pid) continue;
        int which=item.pid==shell_pid;
        ++seen[which];
        if (!item.type) throw std::runtime_error("handle type redacted");
        if (counts) {
            auto it=types.names.find(item.type);
            auto& histogram=(*counts)[which];
            if (it!=types.names.end()) ++histogram[it->second];
            else ++histogram["type-"+std::to_string(item.type)];
        }
        if (item.type==types.port) ++sample[4*which+3];
        if(sections && types.names.contains(item.type) && types.names.at(item.type)=="Section")
            (*sections)[which][std::to_string(item.handle)]=section_name(processes[which].get(),item.handle);
    }
    if (!seen[0] || !seen[1]) throw std::runtime_error("missing product handles");
    return sample;
}
}
