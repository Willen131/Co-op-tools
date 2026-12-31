// Purpose: Classify and prepare local file previews.
// Entry: imagePreview, directoryPreview, previewText.
// Thread: Host STA.
// Ownership: Preview strings returned by value.
// Scope: Internal to search_omni.
// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "search.h"
#include <algorithm>
#include <coop/RustContentKernel.h>

namespace coop::search_omni {
inline bool imagePreview(View name) {
    const auto dot=name.rfind(L'.');
    if(dot==View::npos) return false;
    const auto ext=lower(name.substr(dot));
    for(auto item:{L".png",L".jpg",L".jpeg",L".gif",L".webp",L".bmp",L".ico",L".heic",
                   L".heif",L".avif",L".svg",L".tif",L".tiff",L".jxl",L".dng",L".raw"})
        if(ext==item) return true;
    return false;
}
inline Str directoryPreview(Str path,Token token) {
    if(!readableResult(path,true)) return {};
    if(!path.ends_with(L'\\')) path+=L'\\';
    WIN32_FIND_DATAW item{};
    struct Find {
        HANDLE handle;
        ~Find(){if(handle!=INVALID_HANDLE_VALUE) FindClose(handle);}
    } find{FindFirstFileExW((path+L"*").c_str(),FindExInfoBasic,&item,FindExSearchNameMatch,nullptr,0)};
    Str list=path+L"\r\n\r\n";
    if(find.handle==INVALID_HANDLE_VALUE) return list;
    unsigned rows{};
    do {
        if(token.cancelled()) return {};
        if(item.dwFileAttributes&(FILE_ATTRIBUTE_REPARSE_POINT|FILE_ATTRIBUTE_HIDDEN|FILE_ATTRIBUTE_SYSTEM))
            continue;
        if(!safe(path+item.cFileName)) continue;
        list+=item.cFileName;
        if(item.dwFileAttributes&FILE_ATTRIBUTE_DIRECTORY) list+=L'\\';
        list+=L"\r\n";
        if(++rows==256) {list+=L"…";break;}
    } while(FindNextFileW(find.handle,&item));
    return list;
}
inline Str previewText(const std::vector<BYTE>& bytes) {
    size_t bom{};
    auto encoding=coop_rs_detect_encoding(bytes.data(),bytes.size(),&bom);
    if(!encoding || bom>=bytes.size()) return {};
    const auto data=bytes.data()+bom;
    const auto size=bytes.size()-bom;
    Str text;
    if(encoding==2 || encoding==3) {
        for(size_t i=0;i+1<size;i+=2)
            text+=static_cast<wchar_t>(data[i+(encoding==3)]|(data[i+(encoding==2)]<<8));
    } else {
        text.resize(size);
        int count=MultiByteToWideChar(encoding==4?936:CP_UTF8,0,reinterpret_cast<const char*>(data),
            static_cast<int>(size),text.data(),static_cast<int>(text.size()));
        text.resize(count);
    }
    Str output;
    for(auto c:text) {
        if(c==L'\n' && !output.ends_with(L'\r')) output+=L'\r';
        output+=c?c:L' ';
    }
    return output;
}
void SetPreviewLauncher(bool (*launcher)(std::wstring_view) noexcept) noexcept;
bool hasPreviewLauncher() noexcept;
Status quickLook(const Str& path);
}
