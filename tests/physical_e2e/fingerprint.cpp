// Purpose: validate six pinned release images against the integrated receipt.
// Entry: Session::verify_release.
// Scope: exact SHA-256, COFF timestamp, size and NTFS write time.
// Thread: before process creation.
// Ownership: session keeps all validated files read-locked.
// Failure: reject incomplete, stale, redirected or additional executables.
#include "release_session.h"
#include <bcrypt.h>
#include <nlohmann/json.hpp>
#include <cstring>

namespace physical {
HANDLE Session::pin(const fs::path& file) {
    auto h=take(CreateFileW(file.c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,
                            FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
    BY_HANDLE_FILE_INFORMATION info{};
    require(GetFileInformationByHandle(h.get(),&info) && info.nNumberOfLinks==1 &&
        !(info.dwFileAttributes&(FILE_ATTRIBUTE_DIRECTORY|FILE_ATTRIBUTE_REPARSE_POINT)),"invalid image link");
    return pinned.emplace_back(std::move(h)).get();
}

namespace {
std::vector<BYTE> read(HANDLE file,DWORD limit) {
    LARGE_INTEGER length{};
    require(GetFileSizeEx(file,&length) && length.QuadPart>0 && length.QuadPart<=limit,"image size");
    std::vector<BYTE> bytes(static_cast<size_t>(length.QuadPart));
    DWORD n{};
    require(ReadFile(file,bytes.data(),DWORD(bytes.size()),&n,nullptr) && n==bytes.size(),"image read");
    return bytes;
}

std::string hash(std::vector<BYTE>& bytes) {
    BYTE sum[32]{};
    require(BCryptHash(BCRYPT_SHA256_ALG_HANDLE,nullptr,0,bytes.data(),ULONG(bytes.size()),sum,sizeof(sum))>=0,
        "image hash");
    std::string result;
    for (auto b:sum) {
        result+="0123456789abcdef"[b>>4];
        result+="0123456789abcdef"[b&15];
    }
    return result;
}
}

void Session::verify_release() {
    check_tree(ctx.release);
    check_tree(root/L".build/integrated");
    pin(ctx.release/L"portable.flag");
    require(fs::file_size(ctx.release/L"portable.flag")==0,"portable flag");
    auto bytes=read(pin(root/L".build/integrated/fingerprint-release.json"),1024*1024);
    auto receipt=nlohmann::json::parse(bytes);
    auto& images=receipt.at("images");
    require(images.size()==6,"receipt must contain six images");
    int count{};
    for (auto& entry:fs::directory_iterator(ctx.release))
        if (!_wcsicmp(entry.path().extension().c_str(),L".exe")) ++count;
    require(count==6,"unexpected release executable set");
    for (auto [role,name]:std::initializer_list<std::pair<const char*,const char*>>{
        {"host","CoopTools.exe"},{"shell","CoopTools_GpuiShell.exe"},{"guard","CoopTools_KeyGuard.exe"},
        {"viewer","CoopTools_PhotoViewer.exe"},{"service","CoopTools_SearchService.exe"},{"cli","coop-tools-cli.exe"}}) {
        auto item=images.at(role);
        auto file=pin(ctx.release/name);
        auto image=read(file,256*1024*1024);
        require(item.at("name")==name && item.at("size")==image.size() && item.at("sha256")==hash(image),
            "release fingerprint mismatch");
        IMAGE_DOS_HEADER dos{};
        require(image.size()>=sizeof(dos),"short executable");
        std::memcpy(&dos,image.data(),sizeof(dos));
        IMAGE_NT_HEADERS64 nt{};
        require(dos.e_magic==IMAGE_DOS_SIGNATURE && dos.e_lfanew>=0 &&
            size_t(dos.e_lfanew)+sizeof(nt)<=image.size(),"invalid executable");
        std::memcpy(&nt,image.data()+dos.e_lfanew,sizeof(nt));
        require(nt.Signature==IMAGE_NT_SIGNATURE && nt.FileHeader.TimeDateStamp==item.at("pe_timestamp"),
            "PE timestamp mismatch");
        FILETIME write{};
        require(GetFileTime(file,nullptr,nullptr,&write),"write time");
        auto ticks=(ULONGLONG(write.dwHighDateTime)<<32)|write.dwLowDateTime;
        auto ns=(ticks-116444736000000000ULL)*100;
        require(item.at("written_ns")==ns && receipt.at("started")<=ns/1000000000 &&
            receipt.at("finished")>=ns/1000000000,"release write time mismatch");
        ctx.record(std::string("fingerprint.")+role,true,item.dump());
    }
}
}


// WU02 deliberately uses fresh byte-identical copies, not the physical
// candidate's write times or empty portable.flag. Validate and pin the actual
// original release first, then compare every staged image to the same receipt.
void physical::Session::verify_staged_release() {
    const auto original=root/L"bin/release";
    check_tree(original);check_tree(ctx.release);check_tree(ctx.release/L"data");
    check_tree(root/L".build/integrated");
    // Hold directory handles without FILE_SHARE_DELETE before checking files,
    // so a verified path cannot be redirected by replacing a parent directory.
    auto pinDirectory=[&](fs::path dir) {
        dir.make_preferred();
        auto handle=take(CreateFileW(dir.c_str(),FILE_READ_ATTRIBUTES,FILE_SHARE_READ|FILE_SHARE_WRITE,nullptr,
            OPEN_EXISTING,FILE_FLAG_BACKUP_SEMANTICS|FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
        BY_HANDLE_FILE_INFORMATION info{};
        require(GetFileInformationByHandle(handle.get(),&info) &&
                (info.dwFileAttributes&FILE_ATTRIBUTE_DIRECTORY) &&
                !(info.dwFileAttributes&FILE_ATTRIBUTE_REPARSE_POINT),"redirected WU02 directory");
        wchar_t final[32768]{};
        const auto size=GetFinalPathNameByHandleW(handle.get(),final,32768,FILE_NAME_NORMALIZED|VOLUME_NAME_DOS);
        require(size>4 && size<32768 && !wcsncmp(final,L"\\\\?\\",4) &&
                !_wcsicmp(final+4,dir.c_str()),"WU02 directory identity mismatch");
        pinned.emplace_back(std::move(handle));
    };
    for(const auto& dir:{root,root/L"bin",original,root/L".build",root/L".build/integrated",
                         root/L".build/wu02",ctx.work.parent_path(),ctx.work,ctx.release,ctx.release/L"data"})
        pinDirectory(dir);
    LARGE_INTEGER flagSize{};
    require(GetFileSizeEx(pin(original/L"portable.flag"),&flagSize) && !flagSize.QuadPart,"source portable flag");
    for(const auto& flag:{ctx.release/L"portable.flag",ctx.release/L"data/pure_offline.flag",
                          ctx.release/L"data/search-fixture.flag"}) {
        const auto bytes=read(pin(flag),1);
        require(bytes.size()==1 && bytes[0]=='1',"invalid WU02 fixture flag");
    }
    auto recorded=read(pin(root/L".build/integrated/fingerprint-release.json"),1024*1024);
    const auto receipt=nlohmann::json::parse(recorded);
    const auto& images=receipt.at("images");
    require(images.size()==6,"receipt must contain six images");
    auto exactInventory=[](const fs::path& dir) {
        int count=0;
        for(const auto& entry:fs::directory_iterator(dir))
            if(!_wcsicmp(entry.path().extension().c_str(),L".exe")) ++count;
        require(count==6,"unexpected release executable set");
    };
    exactInventory(original);exactInventory(ctx.release);
    for(auto [role,name]:std::initializer_list<std::pair<const char*,const char*>>{
        {"host","CoopTools.exe"},{"shell","CoopTools_GpuiShell.exe"},{"guard","CoopTools_KeyGuard.exe"},
        {"viewer","CoopTools_PhotoViewer.exe"},{"service","CoopTools_SearchService.exe"},{"cli","coop-tools-cli.exe"}}) {
        const auto& item=images.at(role);
        const auto source=pin(original/name);
        const auto staged=pin(ctx.release/name);
        auto verifyImage=[&](HANDLE file) {
            auto image=read(file,256*1024*1024);
            require(item.at("name")==name && item.at("size")==image.size() && item.at("sha256")==hash(image),
                "WU02 staged/source fingerprint mismatch");
            IMAGE_DOS_HEADER dos{};
            require(image.size()>=sizeof(dos),"short executable");
            std::memcpy(&dos,image.data(),sizeof(dos));
            IMAGE_NT_HEADERS64 nt{};
            require(dos.e_magic==IMAGE_DOS_SIGNATURE && dos.e_lfanew>=0 &&
                    size_t(dos.e_lfanew)+sizeof(nt)<=image.size(),"invalid executable");
            std::memcpy(&nt,image.data()+dos.e_lfanew,sizeof(nt));
            require(nt.Signature==IMAGE_NT_SIGNATURE && nt.FileHeader.Machine==IMAGE_FILE_MACHINE_AMD64 &&
                    nt.OptionalHeader.Magic==IMAGE_NT_OPTIONAL_HDR64_MAGIC &&
                    nt.FileHeader.TimeDateStamp==item.at("pe_timestamp"),"PE timestamp or architecture mismatch");
        };
        verifyImage(source);verifyImage(staged);
        FILETIME write{};
        require(GetFileTime(source,nullptr,nullptr,&write),"source write time");
        const auto ticks=(ULONGLONG(write.dwHighDateTime)<<32)|write.dwLowDateTime;
        require(ticks>=116444736000000000ULL,"invalid source write time");
        const auto ns=(ticks-116444736000000000ULL)*100;
        require(item.at("written_ns")==ns && receipt.at("started")<=ns/1000000000 &&
                receipt.at("finished")>=ns/1000000000,"source write time mismatch");
        ctx.record(std::string("wu02.fingerprint.")+role,true,item.dump());
    }
}
