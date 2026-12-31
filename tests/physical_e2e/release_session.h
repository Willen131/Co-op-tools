// Purpose: pin a single portable release and its owned data directory.
// Entry: Session::prepare, start and stop.
// Scope: workspace-local test artifacts and directly launched job only.
// Thread: verifier foreground controller.
// Ownership: job and file locks survive until shutdown.
// Failure: reject mismatched receipts, foreign PIDs and existing data.
#pragma once
#include "physical.h"
#include <memory>
#include <functional>
#include <stdexcept>

namespace physical {
namespace fs=std::filesystem;
inline const fs::path root=LR"(F:\Co-op tools)";
inline void require(bool ok,const char* error) {
    if (!ok) throw std::runtime_error(error);
}
using Handle=std::unique_ptr<void,decltype(&CloseHandle)>;
inline Handle take(HANDLE value) {
    require(value && value!=INVALID_HANDLE_VALUE,"Win32 handle unavailable");
    return Handle(value,CloseHandle);
}
inline void check_tree(const fs::path& folder) {
    fs::path here=folder.root_path();
    for (const auto& part:folder.relative_path()) {
        here/=part;
        auto attr=GetFileAttributesW(here.c_str());
        require(attr!=INVALID_FILE_ATTRIBUTES && (attr&FILE_ATTRIBUTE_DIRECTORY) &&
                !(attr&FILE_ATTRIBUTE_REPARSE_POINT),"directory missing or redirected");
    }
}
struct Session {
    Context& ctx;
    Handle job{nullptr,CloseHandle}, host{nullptr,CloseHandle}, shell{nullptr,CloseHandle};
    std::vector<Handle> pinned;
    Handle data_dir{nullptr,CloseHandle};
    bool created{};
    explicit Session(Context& c):ctx(c) {}
    void prepare();
    // WU02 may retain verified short-lived guards during this existing job scan.
    void start(const std::function<bool(DWORD)>& verifiedGuard={},HANDLE pickerController=nullptr,HANDLE pickerOuter=nullptr);
    void stop();
    HANDLE pin(const fs::path& file);
    void verify_release();
    void verify_staged_release();
};
}
