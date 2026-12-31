// Purpose: Implements sibling scanning, natural sort and UTF conversion.
// Entry: functions declared in viewer_folder.h.
// Layer: L5 ui_host
// Thread: thread-safe stateless helpers.
// Ownership: owning std::wstring/std::vector returns.
// License: GPL-3.0

#include "viewer_folder.h"
#include "viewer_constants.h"

#include <coop/foundation.h>
#include <coop/ui_d2d/Acrylic.h>
#include <shlwapi.h>
#include <algorithm>
#include <cwctype>
#include <filesystem>
#include <iomanip>
#include <sstream>

namespace coop::viewer {
namespace {

bool ascii_eq_ci_wide_narrow(std::wstring_view w, std::string_view n) noexcept {
    if (w.size() != n.size()) return false;
    for (size_t i = 0; i < w.size(); ++i) {
        wchar_t wc = w[i];
        if (wc >= L'A' && wc <= L'Z') wc = static_cast<wchar_t>(wc + (L'a' - L'A'));
        if (wc != static_cast<wchar_t>(static_cast<unsigned char>(n[i]))) return false;
    }
    return true;
}

} // namespace

std::wstring file_name_of(std::wstring_view path) {
    const size_t pos = path.find_last_of(L"\\/");
    return std::wstring(pos == std::wstring_view::npos ? path : path.substr(pos + 1));
}

std::wstring parent_dir_of(std::wstring_view path) {
    const size_t pos = path.find_last_of(L"\\/");
    if (pos == std::wstring_view::npos) return {};
    if (pos == 2 && path.size() >= 3 && path[1] == L':') return std::wstring(path.substr(0, 3));
    return std::wstring(path.substr(0, pos));
}

std::wstring file_extension_lower(std::wstring_view path) {
    const auto name = file_name_of(path);
    const size_t dot = name.rfind(L'.');
    if (dot == std::wstring::npos || dot + 1 >= name.size()) return {};
    std::wstring ext = name.substr(dot + 1);
    for (auto& ch : ext) ch = static_cast<wchar_t>(std::towlower(ch));
    return ext;
}

bool is_supported_image_path(std::wstring_view path) noexcept {
    const size_t slash = path.find_last_of(L"\\/");
    const std::wstring_view name = slash == std::wstring_view::npos ? path : path.substr(slash + 1);
    const size_t dot = name.rfind(L'.');
    if (dot == std::wstring_view::npos || dot + 1 >= name.size()) return false;
    const std::wstring_view ext = name.substr(dot + 1);
    for (const auto cand : kSupportedExtensions) {
        if (ascii_eq_ci_wide_narrow(ext, cand)) return true;
    }
    return false;
}

std::wstring open_image_filter() {
    using namespace std::string_literals;
    const auto language = ui_d2d::CurrentAppearance().language;
    std::wstring value;
    const auto appendLabel = [&value](std::wstring label) {
        // A translated label must never introduce a new filter field.
        std::replace(label.begin(), label.end(), L'\0', L' ');
        value += label;
        value += L'\0';
    };
    appendLabel(ui_d2d::ResolveHudText("viewer.filter_supported", language));
    for (const auto ext : kSupportedExtensions) {
        if (value.back() != L'\0') value += L';';
        value += L"*.";
        value.append(ext.begin(), ext.end());
    }
    value += L"\0PNG (*.png;*.apng)\0*.png;*.apng\0"
             L"JPEG (*.jpg;*.jpeg;*.jpe;*.jfif;*.pjpeg)\0*.jpg;*.jpeg;*.jpe;*.jfif;*.pjpeg\0"
             L"WebP (*.webp)\0*.webp\0"
             L"AVIF (*.avif)\0*.avif\0"
             L"GIF (*.gif)\0*.gif\0"
             L"BMP (*.bmp;*.dib;*.rle)\0*.bmp;*.dib;*.rle\0"
             L"TIFF (*.tif;*.tiff)\0*.tif;*.tiff\0"
             L"ICO (*.ico;*.cur)\0*.ico;*.cur\0"
             L"SVG (*.svg;*.svgz)\0*.svg;*.svgz\0"
             L"PSD (*.psd;*.psb)\0*.psd;*.psb\0"
             L"QOI (*.qoi)\0*.qoi\0"
             L"TGA (*.tga)\0*.tga\0"
             L"DDS (*.dds)\0*.dds\0"s;
    appendLabel(ui_d2d::ResolveHudText("viewer.filter_all_files", language));
    // The string's c_str() supplies the second NUL after the final pattern.
    value += L"*.*\0"s;
    return value;
}

std::wstring normalize_full_path(std::wstring_view path) {
    if (path.empty()) return {};
    std::wstring in(path);
    DWORD needed = GetFullPathNameW(in.c_str(), 0, nullptr, nullptr);
    if (needed > 0) {
        std::wstring out(needed + 1, L'\0');
        DWORD written = GetFullPathNameW(in.c_str(), static_cast<DWORD>(out.size()), out.data(), nullptr);
        if (written > 0 && written < out.size()) {
            out.resize(written);
            return out;
        }
    }
    std::error_code ec;
    auto abs = std::filesystem::absolute(in, ec);
    return ec ? in : abs.wstring();
}

int compare_natural_names(std::wstring_view a, std::wstring_view b) noexcept {
    try {
        std::wstring wa(a);
        std::wstring wb(b);
        return StrCmpLogicalW(wa.c_str(), wb.c_str());
    } catch (...) {
        return a < b ? -1 : (a > b ? 1 : 0);
    }
}

std::pair<std::vector<std::wstring>, size_t> scan_sibling_images(std::wstring_view targetFile) {
    std::wstring canonical = normalize_full_path(targetFile);
    std::wstring parent = parent_dir_of(canonical);
    if (parent.empty()) return {{canonical}, 0};

    struct KeyedEntry {
        std::wstring full;
        std::wstring name;
        std::wstring lower;
    };
    auto toLower = [](std::wstring_view src) {
        std::wstring dst;
        dst.reserve(src.size());
        for (wchar_t ch : src) dst.push_back(static_cast<wchar_t>(std::towlower(ch)));
        return dst;
    };

    const std::wstring targetName = file_name_of(canonical);
    const std::wstring targetLower = toLower(targetName);
    std::vector<KeyedEntry> keyed;
    std::wstring pattern = parent;
    if (!pattern.empty() && pattern.back() != L'\\' && pattern.back() != L'/') pattern += L'\\';
    pattern += L'*';

    auto lp = coop::foundation::long_path(pattern);
    const std::wstring query = lp ? lp.value() : pattern;
    WIN32_FIND_DATAW fd{};
    HANDLE hFind = FindFirstFileExW(query.c_str(), FindExInfoBasic, &fd,
                                    FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
    bool found = false;
    if (hFind != INVALID_HANDLE_VALUE) {
        struct FindCloser {
            HANDLE h;
            ~FindCloser() { if (h != INVALID_HANDLE_VALUE) FindClose(h); }
        } closer{hFind};
        do {
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
            if (!is_supported_image_path(fd.cFileName)) continue;
            std::wstring full = parent;
            if (!full.empty() && full.back() != L'\\') full += L'\\';
            full += fd.cFileName;
            std::wstring name(fd.cFileName);
            std::wstring low = toLower(name);
            if (!found && low == targetLower) found = true;
            keyed.push_back(KeyedEntry{std::move(full), std::move(name), std::move(low)});
        } while (FindNextFileW(hFind, &fd));
    }

    if (!found && !canonical.empty()) {
        std::error_code ec;
        if (std::filesystem::is_regular_file(canonical, ec)) {
            keyed.push_back(KeyedEntry{canonical, targetName, targetLower});
        }
    }

    std::sort(keyed.begin(), keyed.end(), [](const KeyedEntry& lhs, const KeyedEntry& rhs) {
        return StrCmpLogicalW(lhs.name.c_str(), rhs.name.c_str()) < 0;
    });

    std::vector<std::wstring> out;
    out.reserve(keyed.size());
    size_t idx = 0;
    for (size_t i = 0; i < keyed.size(); ++i) {
        if (keyed[i].lower == targetLower) idx = i;
        out.push_back(std::move(keyed[i].full));
    }
    return {std::move(out), idx};
}

std::wstring format_file_size(uint64_t bytes) {
    std::wostringstream oss;
    oss << std::fixed << std::setprecision(bytes >= 1024ull * 1024ull ? 2 : 1);
    if (bytes < 1024ull) return std::to_wstring(bytes) + L" B";
    if (bytes < 1024ull * 1024ull) { oss << (static_cast<double>(bytes) / 1024.0) << L" KB"; return oss.str(); }
    if (bytes < 1024ull * 1024ull * 1024ull) { oss << (static_cast<double>(bytes) / (1024.0 * 1024.0)) << L" MB"; return oss.str(); }
    oss << (static_cast<double>(bytes) / (1024.0 * 1024.0 * 1024.0)) << L" GB";
    return oss.str();
}

std::wstring utf8_to_wide(std::string_view utf8) {
    if (utf8.empty()) return {};
    int needed = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    if (needed <= 0) return {};
    std::wstring out(static_cast<size_t>(needed), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), out.data(), needed);
    return out;
}

std::string wide_to_utf8(std::wstring_view wide) {
    if (wide.empty()) return {};
    int needed = WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), nullptr, 0, nullptr, nullptr);
    if (needed <= 0) return {};
    std::string out(static_cast<size_t>(needed), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), out.data(), needed, nullptr, nullptr);
    return out;
}

} // namespace coop::viewer
