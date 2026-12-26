// Purpose: Portable screenshot style library and lazy image loading
// Entry: BeautyStore
// Layer: L4 capture_snip
// Thread: caller's COM apartment, serialized library writes
// Ownership: catalog owns thumbnails, scene snapshots retain selected pixels
// License: GPL-3.0
#pragma once
#include "BeautyShell.h"
#include "Image.h"
#include <filesystem>

namespace coop::capture_snip {
struct BeautyCard {
    std::wstring id, name;
    BeautyShellOptions shell;
    Image thumbnail;
    bool custom{};
};

std::shared_ptr<const Image> loadBeautyPicture(const BeautyPicture &picture);
Image beautyThumbnail(const BeautyShellOptions &options);
class BeautyStore {
    std::filesystem::path root_;
public:
    explicit BeautyStore(const std::filesystem::path &dataDir);
    static std::vector<BeautyCard> builtins();
    std::vector<BeautyCard> list() const;
    BeautyCard importFile(const std::filesystem::path &path);
    bool remove(const std::wstring &id);
};
} // namespace coop::capture_snip
