// Purpose: Local subtitle and export path selection in the studio surface.
// Entry: Files::open, enter, key, draw.
// Layer: capture_studio
// Thread: Host UI.
// Ownership: One picker per editor, no nested message loop.
// Failure: Keep the last readable directory and show an inline explanation.
#pragma once
#include "media.h"
#include "studio_i18n.h"
#include <coop/ui_d2d/Acrylic.h>
#include <algorithm>
#include <cwctype>

namespace coop::capture_studio {
struct Files {
    struct Entry {fs::path path;bool directory;};
    fs::path folder;
    fs::path confirmOverwrite;
    bool overwriteConfirmed = false;
    std::wstring input,extension,error;
    std::vector<Entry> entries;
    int first=0,index=-1,hover=-1;
    size_t caret=0;
    bool importing{},replace{};
    static constexpr int rows=6;
    void clearOverwrite() noexcept {
        confirmOverwrite.clear();
        overwriteConfirmed=false;
    }
    void set(std::wstring value) {
        clearOverwrite();
        input=std::move(value);
        caret=input.size();
        replace=true;
    }
    bool browse(const fs::path& next) {
        try {
            std::vector<Entry> list;
            if(next.empty()) {
                DWORD drives=GetLogicalDrives();
                for(int i=0;i<26;++i) if(drives&(1u<<i)) {
                    std::wstring root=L"A:\\";
                    root[0]=wchar_t(L'A'+i);
                    auto type=GetDriveTypeW(root.c_str());
                    if(type==DRIVE_FIXED || type==DRIVE_REMOVABLE) list.push_back({root,true});
                }
            } else {
                std::error_code ec;
                fs::directory_iterator it(next,fs::directory_options::skip_permission_denied,ec);
                if(ec) {clearOverwrite();error=std::wstring(tr(Sid::FolderReadError));return false;}
                for(const fs::directory_iterator end;it!=end;it.increment(ec)) {
                    if(ec) {clearOverwrite();error=std::wstring(tr(Sid::FolderReadError));return false;}
                    std::error_code itemEc;
                    bool dir=it->is_directory(itemEc);
                    if(itemEc) continue;
                    if(dir || _wcsicmp(it->path().extension().c_str(),extension.c_str())==0)
                        list.push_back({it->path(),dir});
                }
                std::sort(list.begin(),list.end(),[](const Entry& a,const Entry& b) {
                    return a.directory!=b.directory?a.directory:a.path<b.path;
                });
            }
            entries.swap(list);
            folder=next;
            first=0;index=hover=-1;
            clearOverwrite();
            error.clear();
            return true;
        } catch(...) {clearOverwrite();error=std::wstring(tr(Sid::FolderReadError));return false;}
    }
    void open(const fs::path& start,const wchar_t* ext,bool read) {
        clearOverwrite();
        importing=read;
        extension=ext;
        set(read?L"":L"录屏-"+std::to_wstring(GetTickCount64())+extension);
        if(!browse(folder.empty()?start:folder)) browse({});
    }
    void parent() {
        clearOverwrite();
        if(!folder.empty()) browse(folder==folder.root_path()?fs::path{}:folder.parent_path());
    }
    void choose(int i) {
        if(i<0 || i>=int(entries.size())) return;
        clearOverwrite();
        auto e=entries[i];
        if(e.directory) browse(e.path);
        else {index=i;set(e.path.filename().wstring());}
    }
    static fs::file_status safeStatus(const fs::path& p,std::error_code& ec) noexcept {
        ec.clear();
        const auto st=fs::status(p,ec);
        if(st.type()!=fs::file_type::none &&
           (!ec || ec.value()==ERROR_FILE_NOT_FOUND || ec.value()==ERROR_PATH_NOT_FOUND)) ec.clear();
        return st;
    }
    fs::path enter() {
        if(index>=0 && index<int(entries.size()) && entries[index].directory) {choose(index);return {};}
        if(input.empty()) {clearOverwrite();error=std::wstring(tr(Sid::FilesEnterPath));return {};}
        auto path=(folder/input).lexically_normal();
        if(!path.is_absolute()) {clearOverwrite();error=std::wstring(tr(Sid::FilesPickLocation));return {};}
        std::error_code ec;
        const auto rawSt=safeStatus(path,ec);
        if(ec) {clearOverwrite();error=std::wstring(tr(Sid::FolderReadError));return {};}
        if(fs::is_directory(rawSt)) {browse(path);set(L"");return {};}
        if(!path.has_extension()) path+=extension;
        path=path.lexically_normal();
        const auto afterSt=safeStatus(path,ec);
        if(ec) {clearOverwrite();error=std::wstring(tr(Sid::FolderReadError));return {};}
        if(fs::is_directory(afterSt)) {
            clearOverwrite();
            error=std::wstring(tr(importing?Sid::FilesPickSrt:Sid::DestinationLocked));
            return {};
        }
        const auto parentSt=safeStatus(path.parent_path(),ec);
        if(ec) {clearOverwrite();error=std::wstring(tr(Sid::FolderReadError));return {};}
        if(!fs::is_directory(parentSt)) {clearOverwrite();error=std::wstring(tr(Sid::FilesDirMissing));return {};}
        if(importing) {
            if(!fs::is_regular_file(afterSt)) {clearOverwrite();error=std::wstring(tr(Sid::FilesPickSrt));return {};}
        } else if(fs::exists(afterSt)) {
            if(confirmOverwrite.empty() ||
               _wcsicmp(confirmOverwrite.lexically_normal().c_str(),path.c_str())!=0) {
                confirmOverwrite=path;
                overwriteConfirmed=false;
                error=std::wstring(tr(Sid::OverwriteConfirm));
                return {};
            }
            confirmOverwrite.clear();
            overwriteConfirmed=true;
            error.clear();
            return path;
        }
        clearOverwrite();
        error.clear();
        return path;
    }
    void scroll(int delta) {
        first=std::clamp(first+delta,0,std::max(0,int(entries.size())-rows));
        hover=-1;
    }
    void key(WPARAM k) {
        if(k==VK_SHIFT || k==VK_LSHIFT || k==VK_RSHIFT ||
           k==VK_CONTROL || k==VK_LCONTROL || k==VK_RCONTROL ||
           k==VK_MENU || k==VK_LMENU || k==VK_RMENU) return;
        if(k==VK_UP || k==VK_DOWN) {
            error.clear();
            clearOverwrite();
            if(entries.empty()) return;
            index=std::clamp(index<0?first:index+(k==VK_UP?-1:1),0,int(entries.size())-1);
            first=std::clamp(first,index-rows+1,index);
            if(!entries[index].directory) set(entries[index].path.filename().wstring());
            return;
        }
        if(k=='A' && GetKeyState(VK_CONTROL)<0) {index=-1;error.clear();clearOverwrite();replace=true;return;}
        if(k==VK_DELETE || k==VK_BACK) {
            index=-1;
            error.clear();
            clearOverwrite();
            if(replace) {input.clear();caret=0;}
            else if(k==VK_BACK && caret) input.erase(--caret,1);
            else if(k==VK_DELETE && caret<input.size()) input.erase(caret,1);
        } else if(k==VK_HOME) {index=-1;error.clear();clearOverwrite();caret=0;}
        else if(k==VK_END) {index=-1;error.clear();clearOverwrite();caret=input.size();}
        else if(k==VK_LEFT && caret) {index=-1;error.clear();clearOverwrite();--caret;}
        else if(k==VK_RIGHT && caret<input.size()) {index=-1;error.clear();clearOverwrite();++caret;}
        else return;
        replace=false;
    }
    void character(wchar_t c) {
        if(c<32 || input.size()>=32760) return;
        clearOverwrite();
        if(replace) {input.clear();caret=0;replace=false;}
        index=-1;
        input.insert(caret++,1,c);
        error.clear();
    }
    int row(float y) const {
        if(y<92 || y>=92+rows*29) return -1;
        int i=first+int((y-92)/29);
        return i<int(entries.size())?i:-1;
    }
    void draw(ID2D1RenderTarget* rt,IDWriteTextFormat* font,ID2D1SolidColorBrush* ink,
              const ui_d2d::AcrylicMaterial& mat,float width) const {
        auto text=[&](const std::wstring& str,float y,D2D1_COLOR_F color) {
            ink->SetColor(color);
            rt->DrawText(str.data(),UINT32(str.size()),font,{22,y,width-18,y+22},ink,D2D1_DRAW_TEXT_OPTIONS_CLIP);
        };
        auto path=folder.empty()?std::wstring(tr(Sid::FilesLocalDisk)):folder.wstring();
        const size_t visible=size_t((width-62)/13);
        if(path.size()>visible) path=L"…"+path.substr(path.size()-visible);
        text(path,62,mat.textSecondary);
        for(int i=first;i<std::min(first+rows,int(entries.size()));++i) {
            float y=92+29.f*(i-first);
            if(i==index || i==hover) {
                ink->SetColor(i==index?mat.selectedFill:mat.hoverFill);
                rt->FillRoundedRectangle({{12,y,width-12,y+28},6,6},ink);
            }
            const auto& e=entries[i];
            text((e.directory?L"›   ":L"    ")+(folder.empty()?e.path:e.path.filename()).wstring(),y+4,
                 e.directory?mat.accentColor:mat.text);
        }
        ink->SetColor(replace?mat.selectedFill:mat.hoverFill);
        rt->FillRoundedRectangle({{12,273,width-12,309},8,8},ink);
        std::wstring value=input;
        if(!replace) value.insert(caret,L"│");
        if(caret>visible) value=L"…"+value.substr(caret-visible);
        text(value.empty()?std::wstring(tr(Sid::FilesEnterPath)):value,281,mat.text);
    }
};
}
