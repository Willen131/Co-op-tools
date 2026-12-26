// Purpose: Hand local, verified preview paths to the GPUI shell.
// Entry: quickLook, SetPreviewLauncher
// Thread: Same host STA as CommandBus.
// Ownership: The launcher copies the path before returning.
// Scope: Internal to search_omni.
// SPDX-License-Identifier: GPL-3.0-only
#include "quicklook.h"

namespace coop::search_omni {
namespace {
thread_local bool (*launchPreview)(std::wstring_view) noexcept = nullptr;
}
void SetPreviewLauncher(bool (*launcher)(std::wstring_view) noexcept) noexcept { launchPreview = launcher; }
bool hasPreviewLauncher() noexcept { return launchPreview != nullptr; }
Status quickLook(const Str& path) {
    if (!safe(path) || !accessible(extended(path))) return Status::InvalidArgument;
    if (!launchPreview) return Status::NotRegistered;
    return launchPreview(path) ? Status::Ok : Status::Failed;
}
}
